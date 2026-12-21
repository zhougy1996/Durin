# Asset Reference Simplification Plan

Summary: Give project references one parser, restrict external rewrites to provider data and retire the duplicate Cook traversal.

Last reviewed: 2026-12-19

Status: Archived
Completed: 2026-12-19

## Current Status

Stages 0–5 complete. No outstanding validation failures.

### Stage 5 evidence

Windows, `b77bc2a01` plus test support, tests and documentation only.
Win64-Debug-DurinEditor passed AssetReferenceStoreTests, AssetPackageTests
and CookFunctionalTests together. RetryFixupReopenAndCookWithoutEditorStore
also passed alone. The other eight Stage 4 targets and the separate Sandbox
Game and tool runs remain applicable because their inputs did not change.
RoadWeaver has no direct consumer of the changed APIs.

- A renamed world leaves a map alias. A read-only settings file prevents
  removal until retry. After reopening the project and restarting the asset
  runtime, both map keys resolve, the old package is absent and Defaults.Chosen
  loads by exact path alongside its sibling.
- The same native fixture runs the coordinator without the editor store,
  using a test shader module and a synthetic plugin store. Both passes select
  only Defaults, Levels/New and Plugin. The second pass reuses all three
  packages and produces a byte-identical manifest. Stage 4 covers separate
  process execution with real Sandbox inputs.
- The removed package rewrite contract and standalone Cook query are recorded
  below. No replacement public interface was added.

### Stage 4 evidence

Windows, `3ac7ba680` plus this stage. Removed all three BuildCookReachability
overloads. No workspace source or test callers remain. PackageTests exercises
Acquire directly with owned captures, including after store removal. The
coordinator still owns retained dependency selection and publication.

- The ten Stage 2 targets plus MaterialFunctionTests passed together on
  Win64-Debug-DurinEditor, including invalid roots preserving prior output.
- The first Sandbox Cook after rebuilding the host rejected the stale Game
  receipt. Rebuilding SandboxGameReceipt on Win64-Debug-DurinGame resolved it.
  Clean Sandbox runs before and after selected the same 10 packages and
  produced identical package, bulk, shader, registry and CookState bytes.
  RuntimeCook.json, ExportEvidence.json and their containing manifest changed
  across builds. The rebuilt clean and incremental manifests both had SHA-256
  `B5DB2E538DF17603E8E622470A6B9D7618983F911C66853CD6730C1F4306B91D`.
  All 10 packages hit, reusing 5,939,099 bytes with zero changed bytes.

### Stage 3 evidence

Windows at `0d5b6f4a4` plus this stage. Workspace source and test searches
found no remaining FAssetReferenceStorePackageRewrite or PackageRewrites.
The ordinary package rewrite still reads its bulk companion. CookOutputStore
also still needs ValidateAssetPackageBytes.

- All ten Stage 2 targets passed together on Win64-Debug-DurinEditor.
  AssetReferenceStoreTests passed again after strengthening the disk check.
  FixUpRewritesYamlAndPreservesOtherSettings now unloads and reopens a saved
  package that referenced the same map alias as Project.yaml. Both resolve
  to the replacement after alias removal.
- EditorOperationTests cover externally changed file bytes and dirty hard
  referencers. AssetPackageTests cover tagged hard and soft references,
  registration changes and failed application with byte-identical recovery
  backup and retry. ContentBrowserWorkflowTests cover warning and stale
  confirmation behavior.
- Win64-Debug-DurinGame SandboxGameReceipt passed. The Debug Sandbox Cook
  dry-run selected 10 packages, zero omitted or failed. GrayboxPawn still
  follows the Mesh reference from PlayerPawnDefaults via Game.DefaultData.
  The final test-only change did not affect either product.

### Stage 2 evidence

Windows, Win64-Debug-DurinEditor, `147ef0e7d` plus this stage. The seven
Stage 0 baseline targets, EditorOperationTests, ContentBrowserWorkflowTests
and PrimaryAssetTests passed. The expanded AssetReferenceStoreTests passed
again. The new AssetPackageTests failed-write case passed in isolation.

- One LevelEditor registration captures all three keys. FSoftObjectPath
  already carries a package or a top-level export, so both rewrite endpoints
  and occurrences use it directly. No parallel export-name field or interface.
  Package-only Cook providers continue to project package roots.
- ProjectSettingsReferenceStoreTests cover exact selection and same-package
  rename, moves with siblings, shared map warnings, stale delete confirmation,
  simultaneous map rewrites, external edits, retired handles, read-only retry,
  cross-mount rejection and malformed startup preservation. Host parity covers
  valid, malformed and independently required startup maps. Existing package
  tests cover redirect chains. The mixed-package path uses the same store
  validation and commit as a whole-package repair.
- FailedStoreWriteRetainsRedirectorAndBackupForRetry injects an apply failure,
  compares the staged backup and surviving alias with the original file, then
  reconciles the registry and retries successfully. No real project was edited.

### Stage 1 evidence

Validated on Windows at `7e04c19c8` plus the Stage 1 changes in this commit.
The Stage 0 test changes are in `7e04c19c8`. Win64-Debug-DurinEditor passed
all seven baseline targets plus EditorOperationTests and ContentBrowserWorkflowTests.
The final test-only extension passed AssetReferenceStoreTests and PrimaryAssetTests.
Production inputs were unchanged for the other results.

- The initial typed settings read failed before mounts existed. Retain the
  authored scalar and share ParseGameDefaultData after mount setup. Runtime
  reports invalid syntax and Cook uses registry class checks for the exact
  resolved export. ResolveLevelPackage enforces one world. No new root objects
  or discovery layer were introduced.
- An occurrence flag alone still reads live editor YAML during capture. Skip
  editor-only registrations before Cook dispatch. A malformed disk edit now
  fails editor capture without changing the admitted game roots. The ordinary
  plugin test still observes one capture per run. Settings repair parses and
  updates the fingerprinted document directly.
- The final parity fixture renames Chosen to Moved while Sibling remains
  in Defaults. Both hosts select New and Moved and omit the separate editor
  map. Invalid, missing, ambiguous, wrong-class and NeverCook cases preserve
  publication. Separate data and redirected map tests exercise NeverCook.
- Win64-Debug-DurinGame built SandboxGameReceipt. A Sandbox Debug Cook dry-run
  through DurinAssetTool with no extra roots selected 10 packages and omitted
  or failed none. Explaining /Game/Models/GrayboxPawn traced Game.DefaultData
  through /Game/Gameplay/PlayerPawnDefaults and its Mesh hard reference.
  No new Cook generation was published.

### Stage 0 evidence

At `b7bce48a1` the Win64-Debug-DurinEditor baseline passed AssetReferenceStoreTests,
CookFunctionalTests, AssetPackageTests, AssetCookTests, WorldTests,
SandboxGameplayTests and GameExportContractTests. AssetTests and EngineTests
are directories. Use registered targets. Sandbox MSVC C1902 required running
DevTool outside the sandbox. No native baseline failures remained.

The Stage 0 working tree passed the first three targets again plus
EditorOperationTests and ContentBrowserWorkflowTests. ProjectRootsMatchWithAndWithoutEditorStore
exercises the real coordinator with a renamed map, a separate editor map
and two exports in the defaults package. Both runs select Defaults and New,
report Game.DefaultLevel and preserve YAML. The old provider still advertises
the redundant root. CookResolvesAliasesAndDiscoversExternalRoots independently
checks a synthetic provider's single capture and changing targets.

- Engine owns the settings reader, CookCoordinator and reference registry.
  LevelEditor supplies the sole production store. Sandbox reads the runtime
  DefaultData projection. RoadWeaver has no direct consumer. No package rewrite
  producers were found. FactoryTests, ContentBrowserModelTests, PackageTests and
  CookedAssetTests supply provider doubles or captured inputs.
- Whole-package deletion warns in both feedback and confirmation text and
  rejects a changed fingerprint. Partial deletion rechecks snapshots but
  misses per-key warnings. Automatic rename repairs a whole alias through
  RewriteOnly. Explicit Fix Up can remove verified pure aliases. Mixed packages
  with a package-only external owner retain the alias. Only DefaultLevel is
  enumerated today. Stage 2 owns missing data and startup map warnings.
- The Stage 4 table covers all query callers. The two-redirect map-route case
  also checks exact repair. Migrate the project helper assertion in Stage 1.
  Keep the plugin test independent of the editor host fixture.

## Goal

Adding a project asset reference should require one parsing rule and explicit
use by the relevant consumers. Keep package serialization in the package
pipeline. Make production discovery the only implementation of Cook reachability.
Preserve the existing YAML layout, package formats, Cook outputs, plugin root
support and delete confirmation policy.

### Decisions and boundaries

| Authored key | Identity and validation | Game Cook | Editor mutation |
| --- | --- | --- | --- |
| `Game.DefaultLevel` | Package resolving to a unique top-level DWorld | Required when set | Warn on deletion and rewrite the package |
| `Game.DefaultData` | Exact top-level soft object path resolving to DPrimaryDataAsset or a subclass | Required when set | Warn for the selected object and rewrite its exact destination |
| `Editor.StartupMap` | Project map package under existing editor mount and world rules | Never a root from this key | Warn on deletion and rewrite the package |

Empty or absent values contribute nothing. A map's export name can differ from
the package leaf. A data asset's name can change independently of its package.
Do not derive one from the other. An editor map can still be cooked through an
independent runtime reference.

- Engine project settings own parsing and YAML updates. Cook consumes admitted
  game settings, including the target snapshot used by export. Editor mutation
  reads current disk bytes. Sharing parsing rules must preserve both lifetimes.
- Keep a single project settings provider in LevelEditor. Its entries are for
  editor operations only. Engine collects both game keys directly even without
  LevelEditor. Retain registered third-party Cook roots, their expected classes,
  capture lifetime and registration checks.
- Keep existing external prepare/apply, file fingerprints and verification.
  Delete only the ability to submit arbitrary package bytes. Preserve ordinary
  tagged package rewrites, BulkData checks, staging, backups and recovery.
- Remove the standalone reachability API after migrating callers. No forwarding
  overloads, query mode, graph service, new provider hierarchy, generic key
  descriptors or second transaction interface. Keep AssetRegistry dependency
  queries for thumbnails and streaming independent of Cook policy.
- Defer Cook result redesign, async loading, DDC, GC and package format changes.
  Coordinate overlapping coordinator edits with the
  [game export plan](../../GameExportPipeline.md#stage-4-make-cook-roots-and-target-configuration-declarative).

### UE 5.8 comparison

Paths below are relative to the locally inspected UE 5.8 Engine/Source tree.
Use these ownership examples without importing UE configuration or delegate APIs.

| Source and symbol | Applicable decision |
| --- | --- |
| `Runtime/EngineSettings/Classes/GameMapsSettings.h` fields EditorStartupMap and GameDefaultMap | Keep editor startup separate from runtime defaults |
| `Editor/UnrealEd/Private/CookOnTheFlyServer.cpp` GetGameDefaultObjects, lines 8992–9035, and root collection around 8784–8865 | Collect defaults with provenance before AssetManager policy. Preserve plugin contributions independently |
| `Developer/AssetTools/Private/AssetFixUpRedirectors.cpp` FixupReferencers, lines 838–903 | Handle exact soft paths and collection updates through their respective owners. Retain aliases when external repair fails |

## Implementation Stages

### Stage 0: Characterize current consumers and failure behavior

Dependencies: none. Establish what can be removed and which assertions must
survive. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows for every implementation stage.

- [x] Search source and tests of every project in `Durin.dworkspace` for
  `IAssetReferenceStore`, `FAssetReferenceRewrite`, `PackageRewrites`,
  `BuildCookReachability`, project settings readers and direct root additions.
  Record any new callers here and migrate them before deleting symbols.
- [x] Characterize whole-package and selected-export deletion, automatic
  rename with RewriteOnly, explicit fix-up with deletion, and mixed packages
  in AssetTools. Record which paths currently warn, retain an alias or reject.
  Check the actual confirmation text and feedback, beyond snapshot contents.
- [x] Use isolated project fixtures with two maps, two data exports in one
  package and a redirect changing both package and export name. Record current
  Cook results with the project store absent and registered, using the same
  project and target. Include a synthetic plugin root.
- [x] Check the existing project settings, store, package and Cook cases.
  Record baseline failures separately. Add reproductions of missing behavior
  alongside the implementing change so each landed stage stays green.

Exit when the consumer inventory and characterization identify concrete tests
for all three keys, the independent plugin and all former query call sites.

### Stage 1: Make Engine settings authoritative for game roots

Depends on Stage 0. End with identical game root selection in tool and editor hosts.

- [x] In Engine's ProjectGameSettings.cpp and GameMapsSettings.cpp reuse the
  existing parsed game and map values. Factor exact DefaultData parsing out of
  CookCoordinator.cpp and the unchecked TryCreate projection. Distinguish absent
  from malformed fields and retain the offending key and original diagnostic.
  Keep syntax parsing independent of mount admission and object loading.
- [x] Extend the existing settings reader and update builder only as needed to
  parse a supplied byte snapshot and update selected fields in one document.
  Reuse existing public map operations. Avoid a second YAML parser, a separate
  file read for the fingerprint or a new schema registry.
- [x] Keep target settings acquisition in CookCoordinator. Resolve game roots
  after catalog admission, validate the exact data object and world, and retain
  the existing key names in explanation chains. Preserve required-root conflicts
  with NeverCook and deduplicate packages after validating each named input.
- [x] Switch the project store's DefaultLevel occurrence to editor-only use in
  the same change. Update the test that expects bCookRoot to exercise real
  coordinator discovery with the fixture installed as current project.
  Verify plugin bCookRoot inputs still reach discovery once. Do not filter
  providers by hard-coded ID or remove the registry.
- [x] Verify absent, invalid, missing, wrong-type, ambiguous and redirected
  values. Compare sorted packages and explanation origins with and without
  LevelEditor. Confirm a required-root failure preserves the last publication
  and Cook never edits Project.yaml. Exercise the Sandbox pawn defaults and
  referenced mesh using the existing export fixtures.

Exit when one project root path remains in Cook and each host yields the same
project roots for identical inputs. No application launch is needed for pure
settings tests. Cover startup separately if startup execution changes.

### Stage 2: Repair project references through one editor provider

Depends on Stage 1. End with one coherent update for all affected YAML keys.

- [x] Broaden ProjectDefaultLevelReferenceStore in place and rename its private
  implementation and module member to reflect project settings ownership.
  Keep one registration and stable field IDs. Use one disk read per capture
  for bytes, parsed values and fingerprint. Preserve missing-file behavior.
  An invalid editor-only field must retain its editor diagnostic without
  breaking game Cook through the shared capture path. Skip non-reference
  invalid editor scalars during enumeration and preserve them on unrelated edits.
- [x] Reuse the store occurrence and rewrite records. For an exact reference
  carry the export name alongside its existing package path, with the same
  distinction on both rewrite endpoints. Use existing path types for matching.
  Avoid storing duplicate full paths. Leave package-only providers unchanged
  in meaning. Migrate equality, sorting, verification and all test doubles.
- [x] In AssetDeletion.cpp and AssetDeleteModel.cpp count persistent occurrences
  once per key for whole-package selection. For partial deletion match the exact
  export or the unique selected map. Reuse confirmation and feedback warnings.
  Revalidate before commit. Deletion never edits YAML and a warning alone
  remains overridable. Keep existing hard and live reference blockers.
- [x] In AssetOperations.cpp and AssetRedirectorFixup.cpp use the existing
  FAssetPackageReferenceMapping.Objects pairs for exact rewrites, including
  same-package renames. Use package mapping for maps. For a mixed package
  retain the alias when no unambiguous safe rewrite is available. Never
  silently rewrite a sibling or delete an unresolved alias.
- [x] Prepare all edits against one fingerprint, serialize once, recheck disk
  identity before atomic replacement and recapture afterward. Verify each
  stable ID and complete destination plus the post-write fingerprint before
  alias retirement. Preserve unrelated YAML values, existing backup reporting
  and retry behavior after partial publication.
- [x] Test both maps sharing a target, independent clearing, cross-mount map
  rejection, unrelated siblings, renamed exports, redirect chains, mixed
  aliases, RewriteOnly and RewriteAndDelete. Inject a stale edit, provider
  retirement and failed write. Assert no lost user edits, no premature alias
  removal and successful retry. Re-run Stage 1 host parity with an invalid
  editor map, a valid editor-only map and a map independently required by Game.

Exit when the three fields have deletion and repair coverage through actual
editor operations and unrelated changes survive the full workflow.

### Stage 3: Remove external package byte contributions

Depends on Stage 2 so the reduced interface is proven sufficient for all keys.

- [x] Delete FAssetReferenceStorePackageRewrite and the PackageRewrites member
  from MutationExtensions.h. Remove the corresponding provider loop in
  AssetRedirectorFixup.cpp and only helpers or includes now without users.
- [x] Verify normal hard and soft package reference repair still uses the
  package-owned path. Keep provider Payload for prepared YAML, stale checks,
  module dispatch gates, post-write verification and recovery diagnostics.
- [x] Exercise a package and YAML referring to the same alias. Cover successful
  repair, changed package bytes, dirty package, failed external application
  and a registration change. Verify recoverable aliases and backups on failure.
  Recheck FactoryTests and ContentBrowserModelTests provider doubles.

Exit when workspace code has zero references to the removed symbols and a
provider can no longer stage a package through its rewrite contribution.

### Stage 4: Retire the independent Cook traversal

Depends on Stage 1 and the Stage 2 provider tests. Land after Stage 3 for a
clean consumer audit. Use the existing production entry points below.

| Existing assertion | Destination and evidence |
| --- | --- |
| PackageTests soft targets, dangling targets after deletion, missing or wrong classes | FCookDependencyDiscovery::Acquire with fixture roots and manager, checking membership and failure cause |
| Owned external capture after provider retirement | Acquire with the original capture and a fresh empty capture, proving the provider is never redispatched for the former |
| Alias canonicalization and renamed packages | Existing real Cook cases, checking final package identity, rewritten references and published bytes |
| Project default level contributes a canonical root | Stage 1 coordinator fixture, checking explanation, unchanged YAML and editor-independent discovery |

- [x] Reuse CookedAssetTests discovery fixtures and CookFunctionalTests
  coordinator fixtures. Move assertions to their owning target if private
  discovery is inaccessible. Keep registration lifetime tests independent.
  Dry-run performs preparation too, so use Acquire for discovery-only cases.
- [x] Check differences against production semantics for editor-only and
  build-only dependencies, bundles, NeverCook, plugin roots and redirects.
  Preserve meaningful negative tests without reproducing obsolete helper
  diagnostics or treating every indirect reference as a required game root.
- [x] Remove all three declarations from Asset/References.h and implementations
  from AssetRegistryOperations.cpp. Prune orphaned helpers and includes only
  after checking other consumers. Retain ReadAssetPackageReferences,
  ReadAssetPackageHardTargets and operation validation used elsewhere.
- [x] Confirm no remaining workspace code references BuildCookReachability.
  Compare representative clean and incremental outputs for unchanged valid
  inputs, including package membership and existing manifest checksums.
  Verify invalid roots leave committed output intact.

Exit when each former query assertion has a production-path replacement or a
recorded reason for retirement and only one Cook traversal remains.

### Stage 5: Verify integration and close the plan

Depends on Stages 1–4.

- [x] Validate affected AssetTests and EngineTests coverage plus discovered
  consumers in Engine, Sandbox and RoadWeaver. Batch compatible targets and
  build uncovered host, tool or game consumers separately where needed.
  Use the [result reuse policy](../../../Agents/Testing.md#choose-execution).
- [x] Exercise one end-to-end fixture through rename, fix-up, editor reopen,
  headless Cook and a second unchanged Cook. Confirm exact object identity,
  no editor-only root leakage, expected plugin inclusion and no obsolete alias.
  Include a failed fix-up followed by retry.
- [x] Update [Cooking](../../../Runtime/Assets/Build/Cooking.md),
  [catalog and mutation](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md)
  and [project settings](../../../Workspace/WorkspaceProjects.md) with implemented
  behavior. Remove obsolete helper guidance as its code lands. Follow the
  [documentation workflow](../../../Agents/Documentation.md).
- [x] Record tested revisions, selections, environment, evidence applicability,
  removed symbols and any outstanding failures here. Close only after all
  checks pass. No broad build or full test suite is implied by this plan.

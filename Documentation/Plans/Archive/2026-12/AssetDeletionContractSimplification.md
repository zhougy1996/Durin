# Asset Deletion Contract Simplification Plan

Summary: Narrow deletion checks to affected assets, files and warnings before reducing model state and tuning ownership queries.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stages 0 through 6 are complete. All nine Stage 6 targets passed. Exact
ownership queries visited the same number of index entries at 1k, 10k and
100k packages. Both Stage 0 gaps have regression coverage. The
[current deletion contract](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md)
covers admission, ownership, callbacks and partial effects.

## Goal

Allow unrelated edits during confirmation without losing protection against
new blockers, changed files or accidental loss of unselected exports. Make
each check answer a question about the next effect. Remove obsolete guarantees
and their tests first, then simplify the model, then measure the remaining work.

Current behavior is documented in [AssetTools deletion](../../../Editor/Architecture/Assets/AssetTools.md#deletion)
and [catalog deletion and fix-up](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md#deletion-and-fix-up).
Update those contracts with each implemented change. This plan covers object,
whole-package and partial-export deletion, including mixed batches and their
folder callers. Keep existing public entrypoints and result semantics. Exclude
undo, transactional rollback, package format changes, replacement of projection
fences and unrelated asset browsing optimizations.

## Decisions

| Current dependency | Selected change | Protection retained |
| --- | --- | --- |
| Exact `Project.yaml` bytes for deletion | Compare affected setting keys and selected targets | Reject changed warnings, project switches and unreliable reads. Keep byte guards for writers. |
| All catalog changes invalidate a batch with partial exports | Use revision drift to trigger scoped validation | Check target presence, affected sources, incoming edges, fences and ownership, including newly introduced participants. |
| Complete metadata equality for potential outside file owners | Compare relevant physical identities and actual ownership | An unreadable plausible owner cannot prove exclusive ownership. |
| Any publication during release stops file removal | Accept proven unrelated changes after callbacks | Stop on conflicts or insufficient evidence. Never replay release. |
| Parallel model and execution state | Keep only state needed across analysis, confirmation or effects | Preserve cancellation, reentry protection and one-shot execution. |

AssetRegistry owns catalog facts, reverse edges and atomic publication.
Engine owns package storage rules, native admission, retirement and persistence.
AssetTools owns user intent, warnings, exact export selection and coordination.
Keep revision checks at publication boundaries. A scoped read does not authorize
future I/O. Retain fresh file hashes, path and write checks, external live owners,
hard references, aliases, loading and dirty-state checks, and recovery after
partial effects. Do not add a public transaction token or global snapshot.

## Stage 0 evidence

Baseline `739ec8f95` uses the runtime at `d7c99b814`. On
`Win64-Debug-DurinEditor`, all five targets in `Build/RegistryBaseline/contractbaseline.log`
passed after probe removal. The selection was EditorOperationTests,
ProjectAssetReferencesTests, EditorAssetWorkflowTests, ContentBrowserDataTests
and ContentBrowserWorkflowTests. ObjectTools and browser/folder entrypoints
share the model. Keep the existing unrelated-damage, mixed bulk, sibling,
incoming reference, locked-file and publication-during-release controls.
Change the unrelated YAML append expectation in Stage 1. Preserve the
malformed unrelated startup field and exact export cases.

| Boundary | Required fact | Current excess or gap |
| --- | --- | --- |
| Scan and confirm | Selected exports, live owners, incoming blockers and warning targets | Deletion retains all project bytes. Partial exports reject any publication. |
| Release and remove | Native admission, callbacks, current file identity and exclusive ownership | Unrelated drift aborts after retirement. Outside inspection errors can disappear from both comparisons. |
| Sibling save | Remaining exports, dirty state and prior registration | A missing record can skip persistence after object retirement. |
| Publish | Absent files, current participants, atomic revision and fencing on partial effects | Keep these checks independent of prior admission. |

**Storage decision.** Authored packages have exclusive physical stems.
`PackageFiles::FindExisting` rejects simultaneous .dasset and .dmap files.
Registry discovery and package persistence check alternate extensions.
Persistence derives .dbulk from the main path, including during extension
transitions. Mount registration rejects overlapping canonical content roots.
Redirectors reference another logical asset and retain their own package.
The tracked sample contains 54 .dasset, 4 .dmap and 8 .dbulk files. Each
bulk file has one main sibling and no main stems collide. No shared format or
migration is required. Stage 2 must guard physical aliases and malformed
publication input, preserve existing ambiguous files for diagnosis and avoid
treating lexical equality alone as proof of unique ownership.

Temporary `EditorOperationTests` probes recorded current behavior
(`contractprobe.log`, `contractgaps.log` under `Build/RegistryBaseline/`).

- A second package record injected with the selected texture's main path
  failed independent ownership inspection. Both deletion passes skipped the
  unreadable candidate and removed the bulk file. Stage 2 must refuse this
  collision without consulting unrelated damaged files.
- Removing a registered partial target in `OnPackageDeleted` stopped the
  batch at the release revision guard. Removing it in the first of two
  partial saves via `OnPackageSaved` retired both selected objects while
  leaving the second file unchanged by a save. Stage 4 must stop before
  retiring the second export. An initially unregistered selection retained
  its unsaved sibling without creating a catalog entry.

**Scan baseline.** One model scan per row and size, six real packages plus
synthetic unrelated records up to N = 1k, 10k and 100k. Temporary counters
measured candidate walks, catalog records visited and calls to
`InspectAssetCompanionFiles` during analysis only. Raw counts are in
`Build/RegistryBaseline/contract0.txt`. No timing claim is made.

| Selection | Walks | Visits | Header inspections |
| --- | ---: | ---: | ---: |
| Whole, no bulk | 0 | 0 | 1 |
| Whole, one bulk | 1 | N | 1 |
| One partial with bulk | 1 | N | 2 |
| Four partials with bulk | 4 | 4N | 8 |
| Whole with bulk plus four partials with bulk | 5 | 5N | 9 |

## Stage 1 evidence

On `5ac3bbf23` plus the Stage 1 implementation and test diff, the five
Stage 0 targets passed on `Win64-Debug-DurinEditor` after removing temporary
instrumentation. See `Build/RegistryBaseline/del1full.log` and
`Build/.agent-state/logs/20261230-042149-769566-65264-ctest.log`.
The first test iteration retained an earlier model's strong owner across
attempts. The test now releases each model before reanalysis.

- Partial world deletion preserved edited YAML byte for byte, including
  a new key, a comment, indentation changes and a reference to the unselected
  sibling. The same warning count with a different key or selected data
  export invalidated confirmation. Invalid YAML and a project switch blocked
  deletion. Existing exact-export, malformed unrelated startup, rename and
  fix-up coverage passed.
- Only the read-only warning projection survives analysis. The pre-release
  check follows file hashing and each remaining partial save checks its own
  affected settings. The shared parser and writer byte guards are unchanged.

## Stage 2 evidence

On `b98cb5c29` plus the Stage 2 diff, all nine targets passed on
`Win64-Debug-DurinEditor`. The Stage 0 selection ran with AssetPackageTests,
AssetMetadataQueryTests, PackageRegistryContractTests and SandboxGameplayTests.
See `Build/RegistryBaseline/d2final.log` and
`Build/.agent-state/logs/20261230-043711-305380-49944-ctest.log`.

- A zero-extent record aliasing an existing texture through a dot component
  and Windows case variation blocks independent inspection, whole and partial
  deletion and save. Save reports InUse and both file hashes survive. A new
  conflict after confirmation also blocks destruction. Missing alternate
  candidates and their metadata-only edits allow deletion.
- All workspace callers request exact files. Folder callers inspect each
  enumerated file. The candidate API now matches normalized files explicitly.
  Whole and partial scans batch their files and repeat ownership inspection
  before release. They retain no outside metadata snapshot. The physical
  save guard checks conflicting stems without reopening a writer-held file.
  Candidate lookup still scans the catalog, now also on saves that write or
  remove bulk. Include that cost in Stage 6 measurements.

## Stage 3 evidence

On `bff9fe025` plus the Stage 3 diff, the nine Stage 2 targets passed on
`Win64-Debug-DurinEditor` after temporary test removal. See
`Build/RegistryBaseline/d3final.log` and
`Build/.agent-state/logs/20261230-044036-050320-62488-ctest.log`.

- Both new tests reproduced the unconditional rejection before the change
  and passed afterward (`d3before.log`, `d3after.log`). Confirmed absences,
  equal-count soft source replacement, a fenced soft source and an introduced
  partial companion conflict all stopped deletion before retirement. A
  metadata-only edit on a soft source and an unrelated publication succeeded.
- A temporary six-case matrix covered whole, partial and mixed selections,
  each with and without external bulk. Replacing a target physical path
  preserved every selected object. Changing only an unrelated timestamp
  allowed deletion with the expected retired count and surviving packages
  (`Build/RegistryBaseline/d3matrix.log`). Release-time drift still stops
  physical removal pending Stage 4.

## Stage 4 evidence

On `d924aa7e9` with the Stage 4 diff, the nine Stage 2 targets passed on
`Win64-Debug-DurinEditor` (`Build/RegistryBaseline/d4suite.log`,
`Build/.agent-state/logs/20261230-044419-389555-5960-ctest.log`).
Three regressions failed before the change and passed afterward
(`d4before.log`, `d4first.log`).

- An unrelated release publication permits removal at the advanced revision
  with one callback. A newly introduced reference retains the files and
  reports the retired object. Removing the second registration from the first
  sibling save preserves that second object, its clean state and file bytes.
  An initially unsaved package remains in memory.
- Existing locked-file and release-time bulk edits exercise partial I/O,
  main-before-bulk order and fresh hashes. A temporary stale publication
  revision injected after removal verified fencing, count and no retry
  (`d4fault.log`). The probe was removed, restoring the tested sources.

## Stage 5 evidence

On `8c1799dcc` plus the Stage 5 diff, all nine Stage 2 targets passed on
`Win64-Debug-DurinEditor` (`Build/RegistryBaseline/d5final.log`,
`Build/.agent-state/logs/20261230-045034-599502-31000-ctest.log`).
Public tests cover cancellation, nested deletion, state progression, repeated
attempts, dirty sibling persistence, counts and mixed folders. The locked
second file test also distinguishes accepted I/O failure from refused retry.

| Before | After |
| --- | --- |
| Raw export pointers in Shapes, object keys in Residents and a second dirty flag and weak package in each partial | One shape per package path holds weak residency, dirty state and generation-aware export keys. All checks use its resolver. |
| Weak object list and repeated search through all pending objects for each partial reference check | Partial selections borrow the stable pending entries. Root refresh is shared. |
| Separate dispatch and execution guards, persistent executed flag | Six booleans reduced to four. Busy guards callbacks and execution, prepared is consumed once, allowed and attempted govern public admission. |
| File checks and sibling saves split across model and execution code | The private executor prepares and checks files, revalidates each remaining selection and saves siblings. Confirmed file hashes remain local to the required interval. |
| Acceptance inferred from a persistent flag after returning an optional error | The call returns acceptance and any removal error. Retired-object count and sibling save diagnostics stay independent. |

## Stage 6 evidence

Temporary counters on `3fc86a5b3` and with the new index followed one scan
and accepted deletion per row. Real packages used external bulk and a selected
sibling for each partial. Synthetic unrelated records filled the starting
catalog to N. Raw samples are in `Build/RegistryBaseline/sixpre.txt` (1k)
and `Build/RegistryBaseline/sixpost.txt` (1k, 10k, 100k). Stage 0 measured
analysis only. Its counters did not include copies or hashes.

Each vector follows analysis / confirmation through release / post-release
whole removal / partial validation / Engine sibling save. Visits count rows
in the previous walk or matching index entries before exclusion. Headers
count ownership inspections and hashes count deletion file identity passes,
excluding serialization and setup. Each indexed vector held at all three
sizes. Header and hash counts matched the 1k pre-index run. Outside candidate
copies were zero in every phase of these conflict-free batches.

| Selection | Stage 0 analysis visits | Pre-index visits at 1k | Indexed visits | Headers | Hash passes |
| --- | ---: | --- | --- | --- | --- |
| Whole without bulk | 0 | 0/0/0/0/0 | 0/0/0/0/0 | 1/1/0/0/0 | 0/1/1/0/0 |
| Whole with bulk | N | 1000/1000/1000/0/0 | 1/1/1/0/0 | 1/1/0/0/0 | 0/2/2/0/0 |
| One partial | N | 1000/1000/0/1000/1000 | 1/1/0/1/1 | 1/0/0/0/0 | 2/2/0/2/0 |
| Four partials | 4N | 1000/1000/0/4000/4000 | 4/4/0/4/4 | 4/0/0/0/0 | 8/8/0/8/0 |
| Whole with bulk and four partials | 5N | 1000/1000/1000/3996/3996 | 5/5/5/4/4 | 5/1/0/0/0 | 8/10/2/8/0 |

A batch walk still scaled with N for each independent save guard. Inverting
mounts would miss physical aliases. The private multimap costs one entry per
physical package and linear work on full publication. Deltas maintain only
changed bindings. Exact lookup work scales on average with requested files
and matching aliases. Outside records are copied once per distinct package
per query. Folder subtree walks remain linear in catalog size. Current header
checks across callbacks and final hashes still scale with affected files and
bytes. These counts do not measure elapsed time or memory consumption.

After removing instrumentation all nine Stage 2 targets passed on
`Win64-Debug-DurinEditor` with the Stage 6 diff
(`Build/RegistryBaseline/d6final.log`,
`Build/.agent-state/logs/20261230-045720-417785-40672-ctest.log`).
Registry tests cover shared stems, exclusions, moves, removals and full
replacement. Editor and save tests retain malformed alias rejection.

## Implementation Stages

Stages run in order. Each stage depends on the preceding acceptance checks.

### Stage 0: Establish deletion boundaries and resolve storage assumptions

- [x] Trace scan, confirmation, release callbacks, physical removal, sibling
  save and publication from [the model](../../../../Engine/Source/Editor/AssetTools/Private/AssetDeleteModel.cpp),
  [package deletion](../../../../Engine/Source/Editor/AssetTools/Private/AssetTools/AssetDeletion.cpp)
  and [Engine removal](../../../../Engine/Source/Runtime/Engine/Private/Asset/AssetPackageRemoval.cpp).
  Record which checks protect an observable outcome and which merely compare
  snapshots. Identify tests to change before changing their expectations.
- [x] Check supported package extensions, mounts, aliases, path normalization,
  discovery, publication, saves and representative assets for legal shared
  main or bulk paths. Distinguish malformed injected records from supported
  storage. Record the decision and compatibility impact before Stage 2.
  Until established, reject ambiguous destructive operations locally.
- [x] Reproduce or rule out two suspected gaps. A plausible outside owner
  fails header inspection on both passes. A previously registered partial
  target disappears or changes identity during an earlier effect. Include
  controls for unrelated damage and initially unsaved packages.
- [x] Exit with a baseline of passing cases, observed failures, affected
  callers and the storage decision. Record baseline scan and header-read
  counts for the Stage 6 workloads without adding permanent instrumentation.

### Stage 1: Remove whole-project byte equality from deletion

- [x] Separate read-only deletion warnings from write-back state in
  [project references](../../../../Engine/Source/Editor/AssetTools/Private/AssetTools/AssetRenameReferences.cpp).
  Re-evaluate the active project and affected key-to-target pairs for
  `Editor.StartupMap`, `Game.DefaultLevel` and `Game.DefaultData`. Preserve
  exact export and unique-world resolution. Compare identities, not counts.
- [x] Update `MapWarningsFollowSelectedWorldAndRecheckSettingsBeforeDeletion`
  in [project tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ProjectAssetReferencesTests.cpp).
  Permit comments, formatting and unrelated keys. Require fresh confirmation
  for changed relevant warnings and stop on an unreadable configuration.
- [x] Exit when unrelated edits survive unchanged on disk, relevant edits
  prevent the affected operation and rename/fix-up still protect concurrent writes.

### Stage 2: Define one companion ownership rule

- [x] Apply the Stage 0 decision to [ownership inspection](../../../../Engine/Source/Editor/AssetTools/Private/AssetTools/AssetCompanionOwnership.cpp)
  and deletion. If ownership is exclusive, prevent conflicting new writes and
  diagnose existing ambiguity without silently discarding records. If sharing
  is supported, preserve legitimate owners and reject removal of a file still
  needed by another package. Record any change to existing caller expectations.
- [x] Distinguish absent, unrelated, owned, ambiguous and unreadable candidates.
  Use the same decision for whole packages, partial saves and folder checks.
  Never silently skip an unreadable possible owner. Check current headers even
  when cached bulk extent is zero. Keep unrelated corrupt files out of scope.
- [x] Exit when tests cover both inspection passes, new competing owners,
  missing candidates, path aliases and unrelated damage. Remove redundant
  comparisons of unrelated owner metadata. Defer indexing to Stage 6.

### Stage 3: Scope confirmation checks to deletion participants

- [x] Remove unconditional revision rejection for partial exports, including
  selections without bulk files. Reuse scoped referencer validation and
  recheck affected ownership at a consistent revision. Include absent targets,
  empty incoming buckets and newly introduced owners. Stop if coherence
  cannot be established.
- [x] Keep exact object checks for siblings, current live owners and new hard
  or redirect blockers. Preserve confirmed soft edge identities and projection
  fences. Recheck the selection before the first destructive effect.
- [x] Exit when whole, partial and mixed batches accept unrelated publications
  with and without bulk files, while relevant changes stop execution before
  retirement. Include equal-count source replacement and changed target identity.

### Stage 4: Validate remaining work after callbacks and partial effects

- [x] After release, distinguish unrelated drift from changed participants
  using a fresh coherent read. Carry the accepted revision into Engine
  publication. Preserve independent native admission and publication guards.
  If proof fails, retain files and report retirement without retrying callbacks.
- [x] Before each partial mutation, verify the original registration state,
  physical identity, references, ownership and file bytes against current facts.
  Account for earlier successful removals and saves. Never mark exports as
  garbage and then silently skip persistence because a registered target vanished.
- [x] Exit when unrelated callback publications proceed, new blockers retain
  files, changed siblings stop before mutation, and an initially unsaved package
  remains supported. Verify final per-file hashes, main-before-bulk order,
  accurate retired-object counts, no repeated effects and fencing after partial
  I/O or failed publication. Do not promise rollback.

### Stage 5: Reduce deletion model responsibilities

- [x] Keep selection, progress, warnings, confirmation and results in
  [FAssetDeleteModel](../../../../Engine/Source/Editor/AssetTools/Private/AssetDeleteModelPrivate.h).
  Keep short-lived file checks and execution data local to the existing
  private deletion code. Reuse `FConfirmedFile` and prepared package records.
- [x] Remove duplicate shape or resident state and overlapping lifecycle flags
  where the remaining transitions enforce the same behavior. Distinguish
  action acceptance, actual object retirement and persistence failure.
- [x] Exit with a before/after inventory of removed state and checks. Verify
  cancellation, nested calls, retry prevention, dirty siblings, selection
  counts and mixed-folder behavior through public callers.

### Stage 6: Measure and narrow remaining ownership queries

- [x] Compare fixed selections against 1k, 10k and 100k registered packages
  and vary selection size at fixed catalog size. Cover no bulk, one bulk,
  many partial exports and mixed batches. Record catalog visits, candidate
  copies, header reads and hash passes per phase against Stage 0.
- [x] Eliminate repeated full-catalog walks per file. Prefer direct lookup
  from established storage rules or one batched candidate pass. Add a maintained
  path index only if measurements justify its update cost. Keep folder subtree
  queries distinct from exact file queries.
- [x] Exit with no ownership scan for selections without companions, no
  per-file global scan for exact ownership and no repeated candidate header
  inspection within one unchanged phase. Keep required reads across callbacks
  and final byte checks. Report remaining linear costs and validation evidence.

## Verification and handoff

Use the [build workflow](../../../Agents/BuildAndRun.md) and
[test selection rules](../../../Agents/Testing.md#choose-execution). Start with
[deletion tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/AssetDeletionTests.cpp)
in `EditorOperationTests` and `ProjectAssetReferencesTests` for settings.
Cover changed Engine and Registry boundaries with `AssetPackageTests`,
`PackageRegistryContractTests` and `AssetMetadataQueryTests` as applicable.
Verify affected editor and folder callers with `EditorAssetWorkflowTests`,
`ContentBrowserDataTests` and `ContentBrowserWorkflowTests`. Trace any shared
API change across workspace projects and validate affected consumers.

Record tested revisions, relevant inputs, target results, failures and remaining
gates here. Keep raw samples under `Build/`. Reuse passing evidence for unchanged
inputs. Complete only after all stage exits, current contract updates and
[documentation validation](../../../Agents/Documentation.md#validate-changes).

# Asset Registry Scoped Queries Plan

Summary: Remove redundant publication state before indexing referencers, narrowing snapshots and reducing unrelated edit conflicts.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stages 0 through 5 are complete. The final 12-target Windows Debug run
passed across Engine and Sandbox. Fixed-degree reads stayed bounded from
1k to 100k packages. Full reads, conservative admission cases, measurement
limits and validation logs are recorded below. See the
[catalog contract](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md)
for current behavior.

## Goal

Make the cost of finding referencers depend on the requested targets and
their incoming edges. Preserve coherent reads, deterministic results and
safe rejection of stale participants and failed scans. Keep registry
ownership in AssetRegistry, operation policy in Engine and editor decisions
in AssetTools and ContentBrowser.

Revise the [reference projection contract](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md#reference-projection)
alongside its implementation. Preserve package and cache formats, live/disk
precedence, and the distinction between package edges and exact object
references. Keep global revision checks through Stage 4. Stage 5 narrows
conflict detection only where a fresh scoped read proves the decision safe.
Projection fence replacement needs a separate design. Keep current fence
checks and recovery behavior throughout this plan.

## Evidence and design

In [AssetRegistryState.cpp](../../../../Engine/Source/Runtime/AssetRegistry/Private/AssetRegistryState.cpp),
`CaptureSnapshot` copies the catalog and reference metadata under a shared
lock. `CaptureReferenceEdgesLocked` flattens source buckets and sorts every
edge before `FindReferencers` can use an equal range. Even a single target
pays for the entire graph. `CaptureReferences` and `CapturePublication` also
rebuild this order. Both release and publication in
[AssetPackageRemoval.cpp](../../../../Engine/Source/Runtime/Engine/Private/Asset/AssetPackageRemoval.cpp)
repeat this work. Their separate validation points protect against callbacks.

The UE comparison uses paths relative to its Engine/Source directory.

| UE 5.8.2 source | Observed behavior | Durin decision |
| --- | --- | --- |
| `Runtime/AssetRegistry/Private/AssetRegistryState.cpp` lines 2252–2267 and 2323–2340 | `GetReferencers` finds a cached node by identifier. Dependency edits maintain reverse links. | Maintain incoming edges at publication time. Retain Durin package identity and edge kinds. |
| `Developer/AssetTools/Private/AssetRenameManager.cpp` line 843 and `AssetFixUpRedirectors.cpp` line 598 | Editor operations request referencers of particular packages. | Batch the selected targets under one revision and expand redirect chains only where required. |

### Remove redundant contracts before changing storage

- Accept only expected revision and package metadata for full publication.
  Today [refresh](../../../../Engine/Source/Runtime/AssetRegistry/Private/AssetRegistryRefresh.cpp)
  and [cooked startup](../../../../Engine/Source/Runtime/Engine/Private/Asset/CookedAsset.cpp)
  construct edges and fingerprints that `ValidatePublication` reconstructs.
  AssetRegistry must validate package identity and metadata, then derive
  edges once. A caller cannot submit an inconsistent second projection.
- Remove `FAssetReferenceIndex::IsComplete`, `GetErrors`, their stored state
  and guards on published data. Publication rejects incomplete input and
  failed refresh retains the prior revision. Preserve refresh diagnostics,
  the scan limit of 1,000,000 distinct edges and failure reporting on
  `FAssetCatalogRefreshResult`. A valid prior catalog cannot prove a recent
  scan succeeded. Check the scan outcome wherever fresh discovery is required.
- Remove `FAssetPackageReferenceEdge::SourceFingerprint`, the registry's
  source fingerprint map and accessor. Read file size, timestamp and format
  from the owning package when needed. Preserve physical file validation,
  cache freshness and Engine's exact-reference content hashes in
  [AssetReference.cpp](../../../../Engine/Source/Runtime/Engine/Private/Asset/AssetReference.cpp).

### Index and query design

Use `FPackageData` as the forward representation. Replace private
`ReferenceEdgesBySource` with target buckets keyed by package path. Only
the registry currently reads those source buckets to flatten them.
Use [VisitAssetPackageReferences](../../../../Engine/Source/Runtime/AssetRegistry/Public/AssetRegistry/References.h)
on the old and new records to find affected targets. Remove outgoing links
of the changed source, retain incoming links from other sources even when
the target disappears, and discard empty buckets. Group bulk edits by
target to avoid repeatedly scanning a popular bucket. Build the same
projection from validated full publications. Preserve ordering by target,
source and kind, including case-only changes, and deduplicate by that tuple.
A package with no edges remains discoverable through the catalog.

Expose an owned batch result for requested targets with a revision,
incoming edges and explicit coverage of the requested paths. Include exact
target and source records when needed for mutation. Simple UI reads only
need edges. A queried target with zero incoming edges must be distinguishable
from an unqueried target. Never pass a partial map as a complete snapshot.
Use existing exact lookups and extend `TryCapturePackagesAtRevision` for
additional known paths. For iterative expansion, require the same revision
on each batch. On drift restart the read-only preparation or return stale
before further writes. Never replay committed edits. Release locks before
I/O, object loads, user interaction and callbacks.

## Snapshot decisions

A whole-project traversal needs a stable view when results compare all
entries or the caller must keep reading after the registry changes. Separate
the scope of traversal from the data copied. After Stage 1 a
full publication contains the catalog and expected revision. Registry-owned
indexes never need to travel with it.

### Retain global scope

| Scenario | Minimum retained view and reason |
| --- | --- |
| Mounted scan and complete registry replacement | Validate every incoming package, detect absent packages and publish metadata and derived links atomically. Compare against live state under the writer lock. A second sorted copy of the old graph is unnecessary once validated metadata uniquely determines it. |
| Cache flush, compatibility audit, source reference index rebuild and primary asset discovery | Stable disk catalog or a narrower projection of every package. Cache flush moves the owned disk projection into cache entries. Duplicate primary IDs and missing entries require cross-package comparison. |
| Content Browser initial population, missed-event recovery, picker rebuild and project-wide asset menus | Full merged live/disk asset view for one coherent rebuild. Preserve live shadowing and removal detection. Incremental updates use changed packages. |
| Cook discovery and primary cook rules | Retain one stable disk catalog per coherent operation for redirect resolution, dynamically discovered dependencies, output collisions and directory-wide rules including non-primary packages. Rooted Cook needs stable lookups, not inherently every entry. Retain the catalog copy until there is a cheaper stable view. Neither path consumes global incoming edges. |
| Whole-graph verification | Allow explicit test or diagnostic comparison of every canonical edge and its source metadata, including warm-cache equivalence. No audited interactive caller requires an owned full catalog plus all incoming edges. |

### Scope the reads

| Caller | Required scope and safeguards |
| --- | --- |
| Content Browser counts and Reveal Referencer | One target or visible selection. Preserve category counts, unique sources and deterministic order. |
| Rename and soft repair | Batch old paths, incoming sources and required destination records before identity changes. Keep dirty and live object inspection separate. Preserve the original mapping order and records used after earlier saves. |
| Redirector grouping, repair and retirement | Traverse upstream redirect edges with a visited set and include shared ordinary sources for grouping. Resolve forward chains with existing cycle and depth rules. Refresh affected groups after saves and callbacks before checking persistent references again. A connected component can span the project. |
| Delete model, release and removal publication | Selected packages, incoming sources and exact-object checks. Preserve external hard/redirect blockers, soft-reference policy, native owners and both revision checks. Handle companion ownership separately below. |
| File reconciliation and new package admission | Read presence for touched paths and expected revision. Publish the existing checked delta. No rollback image is consumed. |
| Folder and file transfer, folder deletion, redirector enumeration | Query paths under the requested roots, physical package membership or matching redirectors. A project-wide request may enumerate all matches. Return the matching records without copying unrelated metadata. |

**Companion ownership is a separate proof.** In
[AssetDeletion.cpp](../../../../Engine/Source/Editor/AssetTools/Private/AssetTools/AssetDeletion.cpp),
`ScanPackages` and `ValidatePackages` examine possible owners outside the
selection. Incoming references cannot prove exclusive file ownership.
Preserve sibling-path matching in `CaptureCompanionCandidates` and inspect all matching candidates at
the prepared revision, then recheck files after confirmation. Apply the same
rule to mixed-file operations. A catalog scan to filter candidates is
acceptable. Include packages with no reference edges or cached bulk extent.
No companion check needs the entire reverse graph.

## Stage 0 evidence

On `48f9f43e7`, Windows MSVC `Win64-Debug-DurinEditor`, Intel family 6
model 183 stepping 1, AssetMetadataQueryTests, PackageRegistryContractTests,
AssetCookTests and AssetPackageTests passed. They cover stale publication,
failed refresh retaining the old revision, cold/warm cache and cooked startup.
A temporary parity case also verified a mixed package with two redirects to
one absent hard target, a soft self-edge, an empty source and a case-only
replacement. It observed three distinct edges before replacement and one after.

Engine and Sandbox source/test searches found no additional full-graph
requirement or direct Sandbox consumer. Scan admission in tools and startup
uses refresh results. The published index flags cannot describe freshness.
Package records supply registry fingerprint inputs. Exact object references
retain their independent file content hashes.

Raw samples, summary, fixture scripts and test logs are local in
`Build/RegistryBaseline/` (`raw.csv`, `summary.csv`, `probe.py`, `stats.py`,
`parity.py`). The temporary RegistryProbe.Run fixture used a deterministic
ring at 1k, 10k and 100k packages and a 100k fan-in star, one warm-up and
five measured samples per operation. No randomness or companion I/O.
Single and 16-target reads capture the reference index. Rename and delete
measure the registry snapshot and source lookup or blocker check only.
Rebuild measures synthetic candidate construction and full publication
after metadata acquisition. It excludes disk discovery. Counts describe
projected records/edges, CRT hooks count normal-block allocation requests,
and a heap checkpoint around an index copy estimates retained bytes.

| Ring size | Single median / nearest-rank p95 (ms) | Median lock (ms) | Allocated bytes | Index estimate (bytes) |
| --- | --- | --- | --- | --- |
| 1,000 | 2.68 / 2.75 | 2.60 | 319,663 | 257,094 |
| 10,000 | 36.59 / 37.52 | 35.73 | 3,605,473 | 2,764,614 |
| 100,000 | 467.79 / 507.09 | 459.07 | 39,162,251 | 26,594,630 |

The 100k ring copied 100k edges per reference capture. Median times were
462.09 ms for a batch, 949.70 ms for rename preparation, 927.70 ms for
delete validation, 38.5 microseconds for a delta and 7.33 s for rebuild.
Use the same instrumented Debug workload for comparison. Five samples
make p95 the maximum and cannot establish a release latency target.

## Stage 1 evidence

The Stage 1 source and test changes on `c26f31a52` passed on the Stage 0
host and preset. Full publication now accepts the expected revision and
package records only. Full and incremental updates share edge derivation.
The live index has no scan status or fingerprint map. The two remaining
completeness fields belong to the refresh result. No compatibility wrappers
or direct Sandbox migrations were needed.

Temporary parity and scan-bound checks passed. The scan publication path
accepted 1,000,000 distinct soft edges, rejected the next candidate with
1,000,001 edges and preserved the previous revision, index and path fence.
The temporary entry point and cases were removed. After explicitly rebuilding
both affected translation units, the final binaries contained no probe
symbols. All 12 targets passed in the final run recorded in
`Build/RegistryBaseline/final.log` and
`Build/.agent-state/logs/20261230-023613-034228-3184-ctest.log`.

- AssetMetadataQueryTests, PackageRegistryContractTests, AssetCookTests,
  AssetPackageTests, PrimaryAssetTests and SandboxGameplayTests
- EditorOperationTests, EditorAssetWorkflowTests, EditorShellTests,
  EditorHostToolTests, ContentBrowserWorkflowTests and ContentBrowserDataTests

This closes the contract change only. The index still uses source buckets
and local callers still capture the full graph. Stage 2 owns the storage
change. No speedup is claimed from these correctness runs.

## Stage 2 evidence

On `2e1c632dd` plus the Stage 2 diff, AssetMetadataQueryTests and
PackageRegistryContractTests passed on the Stage 0 preset after removing
temporary probes. The incoming index uses an ordered set per target so a
batch of changes does not repeatedly walk all existing sources. The new
batch API owns target and source records, distinguishes uncovered paths
from empty buckets and can follow upstream redirects under one read lock.
The revision-checked package lookup returns only the requested records.

Temporary tests verified the Stage 0 mixed-edge case, the scan limit,
and coherent reads while a writer alternated hard and soft edges 1,000
times. In the same Debug configuration, replacing every source of one
target took median 29.93 / 329.97 / 3,661.29 ms for 1k / 10k / 100k
sources. The fixture alternated hard and soft references, one warm-up
and five samples per size. Each result matched the existing sorted read.
These are bulk write costs, not the Stage 0 single-delta workload. Local
evidence is in `Build/RegistryBaseline/` under `fan.py`, `fan.csv`,
`s2probe.log`, `s2race.log` and `s2final.log`. Index memory and final
workload comparisons remain Stage 5 gates.

## Stage 3 evidence

On `54e60092a` plus the Stage 3 diff, all 12 Stage 1 targets passed on the
same Windows Debug preset. The final run after removing temporary fixtures
is recorded in `Build/RegistryBaseline/stage3.log` and
`Build/.agent-state/logs/20261230-025037-301880-13284-ctest.log`.
Searches across both projects found no remaining composite snapshot,
whole-index capture or source bucket API. Catalog resolution now serves
Cook and AssetManager. The Content Browser, rename, fix-up, delete and
reconciliation paths use scoped registry reads. The disk catalog scan
for possible companion owners remains until Stage 4. Only candidates
matching the physical scope survive for confirmation.

Regression coverage includes cyclic redirects with a shared source,
a new referencer published during a save callback, independent fix-up
groups, dirty and multi-export edits, partial saves, changed bulk files,
stale revisions and incremental browser updates. A temporary probe compared
merged assets and package records after a replacement and removal against
a full disk rebuild with no live overrides. Both matched.

In `Build/RegistryBaseline/scoped.csv` and `scopeprobe.py`, one warm-up
and five samples on each Stage 0 ring returned one edge per single lookup.
A 16-target query returned 16 edges and 17 records at all three sizes.
Median batch times were 75.2, 73.6 and 73.2 microseconds respectively.
These scoped reads omit the Stage 0 allocation hooks. Compare result sizes
here and reserve instrumented timing comparisons for Stage 5.

## Stage 4 evidence

On `8be01a525` plus the Stage 4 diff, the 12 Stage 1 targets passed on the
same Windows Debug preset. See `Build/RegistryBaseline/stage4.log` and
`Build/.agent-state/logs/20261230-030710-346493-8144-ctest.log`.
Coverage includes Cook reachability, redirects, primary rules, output
collisions, cache reload and folder operations. The save notification test
publishes edits to two records and breaks verification. Restoring native
write time, main bytes and bulk presence recovers the original record and
edges while preserving the independent edit. A directory obstructing main
file replacement instead fences only the affected path.

Both projects were searched. No production caller captures a publication
for rollback. File membership, sibling candidates and merged folder paths
still scan entries but retain only matches. Cache encoding consumes the
owned disk copy. Whole reads remain for the stable Cook view, project
discovery, audit, source index and merged UI rebuilds in the table above.

## Stage 5 evidence

On `ad0d26e14` plus the Stage 5 diff, all 12 Stage 1 targets passed on the
Stage 0 preset after removal of temporary instrumentation. See
`Build/RegistryBaseline/stage5.log` and
`Build/.agent-state/logs/20261230-031234-324612-63328-ctest.log`.
Tests cover unrelated publications, changed participants, newly introduced
referencers and potential sibling owners, and publication during release.
Engine and Sandbox source and test searches confirm no legacy composite
query remains. Full reads are unchanged from Stage 4.

Whole-package deletion can accept unrelated edits after comparing records,
incoming edges and outside owner candidates at one revision. Existing-only
participant admission cannot prove absence or exclude a new source.
Partial exports retain conservative rejection after drift because their
per-file ownership checks are separate. Offline plans retain their coherent
batch revision. Once release callbacks have run, drift stops destruction
without replaying release. Already retired objects may require reloading.
Rename includes absent destinations. Fix-up compares forward chains before
repair and checks persistent references again after saves.

### Scale results

The local `Build/RegistryBaseline/` directory contains `raw5.csv`,
`summary5.csv`, `probe5.py`, `stats5.py` and `probe5final.log`.
The first pass (`raw5initial.csv`) prompted moving full candidate construction
and old storage destruction outside the write lock and reusing unchanged
map keys for replacements. The final probe uses the Stage 0 fixtures, host,
CRT instrumentation, warm-up and five-sample nearest-rank p95. Rebuild lock
time covers exclusive admission. The initial revision read is separate.
All timings below are microseconds unless marked otherwise.

| Ring | Single median / p95 | Single lock median | Batch median / p95 | Rename / delete median | Index bytes |
| --- | --- | --- | --- | --- | --- |
| 1k | 1.3 / 3.1 | 0.9 | 109.8 / 110.4 | 15.6 / 15.5 | 200,519 |
| 10k | 1.5 / 1.6 | 1.1 | 107.5 / 108.9 | 15.6 / 15.6 | 2,102,279 |
| 100k | 1.3 / 1.7 | 0.9 | 107.4 / 108.5 | 15.5 / 15.4 | 20,497,287 |

Each ring single read copied one edge, zero records and allocated 44 bytes.
The 16-target batch copied 17 records and 16 edges with 24,372 allocated
bytes. One-target rename and delete probes copied two records and one edge
with 3,904 bytes. They measure lookup and blocker checks only. The editor
also checks destinations, live objects and files. No read sorts the graph.

At 100k, ring delta median / p95 was 38.0 / 98.3 versus 38.5 / 49.9
at baseline. The five samples ranged from 35.4 to 98.3. Allocation median
fell from 4,528 to 3,952 bytes. Tail latency remains variable. Rebuild
median fell from 7.33 s to 1.42 s with 134 ms exclusive lock time.
The index estimate fell from 26,594,630 to 20,497,287 bytes. Heap estimates
exclude the catalog and temporary peak storage during replacement.

The 100k star still returns 100k edges. Single median was 54.58 ms and
the batch took 1.05 s versus 517 ms at baseline. The new coherent batch
also materializes all 100k source records (118 MB of allocation requests),
where Stage 0 measured only the index. Rename and delete medians were
817 and 660 ms. Star delta median was 40.2 versus 40.0, rebuild 1.56 s
versus 12.50 s and the index estimate 5,600,344 bytes. High-degree reads
remain proportional to actual output. These Debug samples are descriptive,
not production latency guarantees.

## Implementation Stages

At each API change, search both projects for consumers and validate the
owner and affected targets before advancing. Use the
[build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

### Stage 0: Audit contracts and establish a baseline

- [x] Recheck all capture APIs, snapshot type consumers and publication writers
  across Engine and Sandbox source and tests in [Durin.dworkspace](../../../../Durin.dworkspace).
  Record any new global consumer and the fact it needs from every entry.
- [x] Trace writes to completeness flags and reads of fingerprints. Identify
  actual scan freshness requirements and distinguish package edges from
  Engine exact-reference results. Capture failed-scan, stale-publication,
  cache and cooked-startup outcomes before changing public types.
- [x] Compare the existing sorted projection with results derived from package
  metadata. Cover mixed hard/redirect, soft, duplicate, missing target,
  self-reference, case-only and empty-source cases. Reuse existing registry
  and editor tests where they already observe the behavior.
- [x] Record a reproducible baseline under `Build/` with fixed seeds, preset,
  machine, sample counts and warm-up. Use 1k, 10k and 100k packages with
  fixed incoming degree, then a high-fan-in target. Measure single and batch
  reads, rename preparation, delete validation, delta writes and scan rebuild.
  Record median and p95 time, lock duration, copied records/edges, allocated
  bytes and retained index memory. Separate companion I/O from registry work.
- [x] Exit when baseline artifacts and expected results can be reproduced
  independently of the proposed representation and each removed field has
  either no independent consumer or a named replacement source.

### Stage 1: Remove redundant publication and index contracts

- [x] After Stage 0, reduce `FAssetRegistryPublication` to `ExpectedRevision`
  and `Assets`. Move edge derivation into AssetRegistry using the existing
  storage layout and shared reference visitor. Remove caller-built edges,
  fingerprints, error lists and completeness flags. Keep metadata validation,
  scan bounds and atomic publication. Skip rebuilding the old graph for
  equality when validated catalog equality already determines the projection.
- [x] Migrate refresh, cooked startup, offline restore, package admission,
  Rename, Delete, Fixup and all test producers and consumers across both
  projects. Remove unreachable published-state checks. Replace tests that
  manufacture impossible projections with observable rejection of corrupt
  metadata, failed refresh and stale revisions. Update the owning contract.
- [x] Exit before index work when no removed field or compatibility wrapper
  remains, failed scans and over-limit candidates preserve the prior state,
  no-op publications preserve revision and notifications, and cooked startup,
  warm cache and exact-reference hash checks pass.

### Stage 2: Maintain incoming edges and provide scoped reads

- [x] After Stage 1, replace source buckets with the target projection for
  full publication, updates, removals and no-op paths. Publish metadata,
  edges and revision atomically. Preserve invalidation-only fence clearing
  and event order. Failed validation must leave the prior state observable.
- [x] Add the owned batch query and revision-checked record lookup. Reuse
  existing path and projection rules. Avoid a query manager, a cache file
  or a second graph of forward edges.
- [x] Exit when cold scan, warm scan and incremental sequences agree with
  the baseline including metadata-only changes, removed and reintroduced
  targets, stale requests and reads during publication. Check the cost of
  changing many sources of a single target before migrating callers.

### Stage 3: Migrate local operations and remove the composite snapshot

- [x] After Stage 2, migrate Content Browser actions, package admission and
  reconciliation. Then migrate [rename and fix-up](../../../../Engine/Source/Editor/AssetTools/Private/AssetTools/AssetOperations.cpp),
  delete analysis, release and publication using the scopes above.
- [x] Move snapshot resolution and operation validation to catalog data so
  Cook discovery and AssetManager can drop the composite type. Migrate test
  callers, then remove `FAssetRegistrySnapshot`, `CaptureAssetRegistrySnapshot`
  and full reference captures without production users. Keep whole-graph
  comparisons in test support.
- [x] Exercise shared redirect chains, cycles, dirty sources, multi-asset
  packages, partial saves, a new referencer during a callback and companion
  ownership changes. Keep file and fence checks at the point of use since
  they can change without a catalog revision increment.
- [x] Exit when local operations avoid global graph copies, stale decisions
  fail safely, outside companion owners remain protected and incremental UI
  behavior agrees with a full rebuild.

### Stage 4: Narrow global consumers and offline recovery

- [x] After Stage 3, narrow cache flush, folder and ownership reads. Audit
  each retained global capture against the decision table. Verify Cook
  reachability, redirects, rule priority, output collision diagnostics and
  cache round trips. Retain stable Cook catalog semantics.
- [x] Establish every path changed by canonical resave, including companion
  files and save callbacks. Restore affected files after verification failure,
  reread those packages and reconcile through checked registry deltas.
  Preserve recovery diagnostics and isolate unresolved paths on failure.
  Never rebase an old full catalog onto a newer revision for scoped recovery.
- [x] Exit when injected verification and restore failures preserve unrelated
  edits, successful rollback restores the original metadata and references,
  and the full recovery preimage is removed. If the write set cannot be
  bounded, retain exclusive offline recovery and document the blocker
  before closing this gate.

### Stage 5: Scope conflict checks and verify scale

- [x] After Stage 4, keep global revisions for full scans, coherent batch
  reads, event sequences and checked publication. For local operations,
  requery selected records and incoming edges at a fresh coherent revision
  after drift. Compare the facts used in the original decision, including
  new referencers, absent destinations, redirect chains and possible file
  owners. Reuse `ValidateAssetRegistryParticipants` where applicable.
  Existing participants alone cannot detect a newly added source.
- [x] Proceed only when the decision is still valid. Use the freshly checked
  revision for publication and reject further races. Keep conservative
  rejection when equivalence cannot be proven. Do not introduce per-package
  counters or replay irreversible work. Test unrelated edits, changed
  participants, newly introduced blockers and changes during release.
- [x] Rerun Stage 0 workloads on the same setup. With fixed
  selected paths and incoming degree, copied records and edges must stay
  bounded as unrelated packages grow. No local reference query may sort
  all edges. Report write, memory and rebuild tradeoffs and resolve any
  unexplained regression before completion.
- [x] Verify final coverage of registry, package, editor, Cook, maintenance
  and affected Sandbox consumers under the
  [result reuse policy](../../../Agents/Testing.md#choose-execution).
- [x] Record tested revision, selection, results, raw sample locations,
  remaining full reads and outstanding risks here. Update the owning
  documentation and verify both projects have migrated before completion.

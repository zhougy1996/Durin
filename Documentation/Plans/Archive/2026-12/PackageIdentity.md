# Package Identity and Catalog-Independent Loading Plan

Summary: Introduce FPackageId for shared package execution and cooked lookup, and remove global catalog revision checks from ordinary loading.

Last reviewed: 2026-12-28

Status: Archived
Completed: 2026-12-28

## Current Status

All four stages passed on the final source and tests based on `51ce5218c`.
Only documentation changed after the final native runs. Win64 Debug MSVC
with 16 jobs passed the following DevTool selections on 2026-12-28.

- Game and Editor both ran CoreUtilityTests, PackageLinkerContractTests,
  AssetPackageTests, AssetRuntimeLifecycleTests, AssetCookTests,
  PackageRegistryContractTests, PrimaryAssetTests and AssetBulkContainerTests.
  Game passed 8 targets and 515 cases.
- Editor additionally ran AssetPackageReloadTests and MaterialPackageTests,
  passing 10 targets and 598 cases in total.

Engine owns the production read-info and scheduler consumers. Sandbox has no
direct callers. The final audit found no catalog revision in ordinary reads,
execution, flush or result delivery. Registry mutation, cache and resolution
uses remain. The registry shared lock covers locator validation and visibility
changes together because delta and full publication can race owner work.
Notifications run after unlocking. Test gates cover unrelated saves, source
removal, remapping, hint promotion, redirects and retry. Independent
`xxhsum -H3` vectors agree in separate processes for ASCII, numeric, UTF-8
and unmounted plugin names. Injected ID conflicts leave the original entry
intact. Nested flush retains nodes across table growth.

Preserved the Game lifecycle fixture under `Build/IdentityV19` before edits.
A temporary test-only substitution copied the original `CookManifest.bin`,
`CookedRegistry.bin` and `Content/Boot/Default.dasset` into the Game cold boot
test in place of encoding a new package. The migrated loader passed both
reflected default loads. The original package SHA-256 was
`3C1D8623F5AAAD09FB2B7FC3246C40FC9B54D9C45F17BFEA3A849FC2DB442BEE`.
The normal lifecycle test was restored and also passed. Subsequent test
additions and deletion of copy operations on the registry read scope do
not change package bytes, mapping or the executed load path. Changed
documents and the plan collection including archives passed validation
with historical archive link warnings.

## Goal

Loading A through a package request, object request or dependency should
join the same active execution across unrelated catalog edits. A real change
to A's admitted source must still prevent stale publication. A later request
can retry. Keep object identity, cancellation, targeted flush, partial restore,
cycle safety, GC ownership and failure retirement intact.

### UE 5.8 reference

Reviewed local UE 5.8.2 CL 56702186 under
`D:\Programs\UE_5.8\Engine\Source\Runtime`. Locations below are relative
to that directory. The symbol names identify the comparison points.

| UE source | Observed behavior | Durin decision |
| --- | --- | --- |
| `Core/Public/IO/PackageId.h` and `Core/Private/IO/PackageId.cpp`, `FPackageId::FromName` | A typed 64-bit ID hashes the lowercased full name with CityHash64. Zero is invalid. An optional name map checks collisions. | Put the type in Core. Use Durin's name rules and existing hash implementation. Keep paths where collisions must be checked. |
| `CoreUObject/Private/Serialization/AsyncLoading2.cpp`, `FindOrInsertPackage` around 6068 and callers around 6340 and 7371 | Requested and imported packages share a lookup keyed by `Desc.UPackageId`. | Use one resolved identity for roots, predictions promoted to demand and dependencies. Keep request and execution IDs separate. |
| Same file, `FAsyncPackageDesc2` around 851, redirect handling around 6272 and chunk reads around 7630 | UE distinguishes the logical package from `PackageIdToLoad` used for IO. | Engine resolves redirects and supplies physical sources. Durin needs only the resolved logical ID in its graph today. |

These comparisons establish the identity model. The source checks and
redirect behavior below are Durin decisions. No UE binary compatibility,
IoStore, new package manager, DAST v19 change, manifest rewrite or public
path API replacement is required. Leave private batch preparation, explicit
reload, bulk validation policy and export scheduling outside this change.

### Ownership and identity

- **Core** owns `IO/PackageId.h` and its implementation. Provide a strong
  `uint64` value, invalid default, validity, equality, hashing, value access
  and creation from a logical name. Hash the complete UTF-8 package name,
  including mount and numeric suffix, with ASCII A-Z folded to lowercase.
  Preserve other bytes. Exclude the terminator. Use `FXxHash64::HashBuffer`
  (unseeded XXH3-64). A valid name hashing to zero fails admission. Freeze
  the mapping with numeric fixtures. Never hash name pool indices, object
  suffixes, physical filenames, revisions or file contents.
- **CoreDObject** exposes `FPackagePath::GetPackageId()` over the validated
  name. Preserve path equality and layout. Compute IDs at lookup boundaries
  without a global reverse map or a cache in every path. Core has no dependency
  on paths, mounts or AssetRegistry.
- **CoreDObject** keys active executions by `FPackageId`. Keep the canonical
  path on each node for IO, diagnostics and collision checks. On any ID hit
  compare paths using existing package equality before joining. Reject a
  conflicting demand with both paths, leaving the first execution untouched.
  Ignore conflicting optional hints. Preserve stable node addresses across
  insertion, rehash and retirement. Multiple retiring executions may share
  an ID. Keep path ordering for the sorted dependency lookup in `BindImports`.
- **AssetRegistry** provides physical location, size and optional hints under
  its existing read lock. Keep catalog revisions for caches, resolution
  diagnostics, mutation preconditions, removal and cooked registry publication.
- **Engine** owns source validity, redirect resolution and the in-memory
  cooked index. Keep `ExecutionId` for an attempt, request IDs for subscribers
  and digests for content. Preserve the original requested path for errors.

### Changes during loading

| Event | Required result |
| --- | --- |
| Unrelated save, scan or catalog publication during read, PostLoad or package change notification | Continue and deliver the actual result to every subscriber. A published success cannot become stale solely because a callback saved B. |
| Redirect B changes from C to D after A admitted C | Keep A's edge to C and its pins. A fresh resolution of B can choose D. Joining A does not reconstruct its edges. Explicit reload can rebuild A. |
| A hint changes or becomes obsolete | Treat hints as speculative. Only resolved linker imports establish edges. Discard obsolete predictions without poisoning unrelated demand. |
| No source when required IO starts | Use the existing missing-source error for the request or dependency. Preserve resident hits. |
| Admitted file-backed package disappears from the catalog or maps to a different physical source before commit | Reject the affected candidate with `StaleData` even if the old file still exists. Fail unpublished dependents and permit retry. |
| Main or bulk stamp changes, read exceeds reservation, or cooked digest is wrong | Preserve lease, size, generation and integrity checks and their specific errors. No new guarantee for external writes preserving both timestamp and size. |

Capture the physical source when starting a read. Use the current entry for
fresh reads. Check the admitted mapping on the owner before construction
and before publication alongside existing generation checks. Validate all
cycle members before committing any. Use the existing physical path comparison
rules. Skip source checks for resident-only reuse. Do not rescan the closure,
re-resolve settled redirects, assign per-package revision counters or retry
automatically. Already published dependencies retain normal residency.

## Implementation Stages

Follow [build selection](../../../Agents/BuildAndRun.md) and
[test selection and result reuse](../../../Agents/Testing.md#choose-execution).
For each shared API, search source and tests across Engine and Sandbox in
`Durin.dworkspace`, migrate all callers and validate affected targets.
Record the tested revision, configuration, selection and results here.

### Stage 0: Establish the migration boundary

Depends on the shared loader baseline. Exit with a checked list of call
sites, fixtures and affected targets before changing behavior.

- [x] Trace `TAsyncPackageLoader`, `FindPackageReadInfo`, `FPackageReadInfo`,
  `GetAssetCatalogRevision`, `FCookedPackageIndex` and `FindCookedPackage`.
  Separate ordinary load checks from registry and write-side preconditions.
- [x] Verify full-name conversion against `FPackagePath::Parse`, `GetView`
  and `FName` numeric suffix handling. Identify the existing physical source
  comparison and registry mutation thread rules. Confirm whether remapping
  can race the owner commit and document the synchronization boundary.
- [x] Locate existing preparation gates, PostLoad probes and change delegates.
  Select deterministic tests for the table above and a collision fixture
  using an internal lookup boundary without exposing a mutable hash override.

### Stage 1: Introduce stable package IDs

Depends on Stage 0. Exit when Core and CoreDObject tests establish the same
mapping across processes and name insertion orders.

- [x] Implement the Core type and path adapter. Keep invalid paths invalid.
  Derive fixed expected values independently of the production adapter.
- [x] Cover case variants, mixed UTF-8, numbered names including leading
  zeros, different mounts, plugin references before mount, renamed paths
  and unchanged names across content edits. Verify equal paths yield equal
  IDs. Exercise zero and distinct-path collision handling at consumer boundaries.

### Stage 2: Share execution independently of the catalog

Depends on Stage 1. Switch graph identity and source checks together so a
subscriber never joins an execution that still rejects unrelated changes.

- [x] In `AsyncPackageLoader.h` remove node revision and revision parameters
  from attachment, discovery and lookup. Migrate active and retiring containers.
  Handle conflicts before mutating subscriber counts or waiter edges. Test
  failed retirement followed by immediate retry and nested flush during growth.
- [x] In `PackageRead.cpp`, `PackageReadInfo.h` and `AssetRegistryState.cpp`
  remove the ordinary read revision field and comparisons. Handle stale
  speculative reads on promotion. Retain size reservations and leases.
- [x] In `AssetRuntime.cpp` replace the global check in advancement with
  the source checks above. Remove obsolete revision tracing. In
  `AssetAsyncLoad.cpp` remove revision-based completion from `AdvanceGraph`
  and `ResultFor`. Keep real failure context and delegate timing.
- [x] Replace the expectations in `PackageTests.cpp` for
  `CatalogChangeRejectsStaleReadBeforePublication`,
  `CatalogChangeDuringPostLoadRejectsPublicationAndAllowsImmediateRetry`
  and `NewRevisionDoesNotJoinStalePackageRequest`. Block the read explicitly
  where needed. Verify joined sync and async callers receive the same object,
  one PostLoad and successful completion across unrelated saves.
- [x] Exercise notification-time saves, redirect changes, remap with the
  old file intact, removal, stale bulk, genuine PostLoad-time source changes
  and retry. Retain diamond, cycle, cancellation, GC, partial restore,
  targeted flush and shutdown coverage. Verify write-side revision conflicts
  still fail. Exit when the behavior table passes for ordinary loads.

### Stage 3: Use package IDs in the cooked index and close acceptance

Depends on Stage 2. Exit when existing cooked data loads through the new
index and the documented contracts agree with both host configurations.

- [x] Build `FCookedPackageIndex` by ID from existing manifest paths in
  `CookedAsset.cpp`. Retain the path, digest and extension in the entry.
  Reject duplicates and collisions before publishing the index. Check the
  requested path on lookup in `FindCookedPackage`. Preserve digest validation
  and existing path-based import binding within packages.
- [x] Verify valid cooked lookup, duplicate and collision rejection, missing
  packages and tampered content. Load an unchanged pre-migration v19 fixture
  in Game without editor data to catch name representation or index drift.
  Use Editor coverage for live catalog edits, redirected loads and mutation
  conflicts. Validate affected consumer targets identified in Stage 0.
- [x] Audit ordinary read, graph, flush and result paths for remaining
  catalog revision dependencies. Update [object loading](../../../Runtime/Assets/Packages/ObjectLoading.md),
  [streaming](../../../Runtime/Assets/Packages/AssetStreaming.md) and
  [package identity](../../../Runtime/Assets/Packages/AssetPackages.md), and document
  the stable ID rule in the owning Core contract. Record evidence and follow
  the [plan completion rules](../../AGENTS.md#archive-workflow).

# Package Loading Simplification Plan

Summary: Reduce repeated work in ordinary package loading while keeping format safety, compatibility and publication behavior explicit.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

The plan closed after Stage 4. Stages 1–4 constitute the final scope.
Stages 5–9 were cancelled pending a review of the loading architecture.
Any further work requires a separate plan based on that review.

Stage 4 completed in `a80969736` on baseline `57d4d0fc6`. Cook checks
the package projection of the emitted export directory against the existing
registry front matter. The loader links required edges at read admission
and finishes setup only after validating the summary. No format change or
reader callback is needed.

Win64 Debug DurinEditor passed AssetPackageTests, AssetCookTests,
AssetPackageReloadTests, AssetRuntimeLifecycleTests, AssetBulkContainerTests,
CookFunctionalTests, PackageLinkerContractTests and PackageWriterContractTests
(510 passed, one Cook directory symlink case skipped for missing privilege).
The 12-package cycle test blocks the root read until the grandchild starts,
checks one read of a shared dependency, and retries after a corrupt child.

A temporary synchronous LoadPackage probe used a 12-package ring with
4,096 int32 scores per package. Each sample restarted the runtime and
collected objects without flushing the OS file cache. Five separate runs
per build gave median first child submission of 5.60 vs 0.63 ms and
completion of 260 vs 313 ms. In one instrumented build, five repetitions
of late/early/early/late scheduling gave medians of 4.86 vs 0.20 ms to
submission and 308 vs 278 ms to completion. CPU contention was high.
The measurements support earlier submission only. Local microsecond
samples are in `Build/stage4-before.txt`, `Build/stage4-after.txt` and
`Build/stage4-paired.txt`. The timing hooks were removed before validation.

Stage 3 completed on `de4ada3e2` plus the contract review changes.
Win64 Debug DurinEditor passed AssetPackageTests, AssetCookTests,
AssetPackageReloadTests, AssetRuntimeLifecycleTests and AssetBulkContainerTests
(387 cases passed). Cook skipped `WorkspaceRejectsInternalRedirectsWithoutScanningPersistentCache`
because Windows denied directory symlink creation. Ordinary and private
loads now ignore aliases and collisions inside discarded values. The first
stamp recheck moves to reservation, so dependency discovery can precede
stale input rejection. Publication still checks the entire cycle.

Stage 1 completed against baseline `bc57adcd1`. The new removed-container
test passed before and after refactoring. Seven focused Editor cases passed,
including nested redirects, collisions, deprecated evidence, removed references,
cooked rejection and private batch ownership. Win64 Debug Editor passed all
seven selected targets and Game passed all five shared targets (package, bulk
container, Cook, metadata query and runtime lifecycle). Editor also covered
reload and Cook functional tests. Engine and Sandbox have no references to
the retired walks. No timing claim is made.

Stage 2 completed against `d030aa2f3`. A temporary Editor probe on
a 524,959-byte main image measured 436 header, 38 directory, 524,406
export, 62 thumbnail table, 1 thumbnail image and 524,927 saved-hash input
bytes. A 490-byte directory prefix hashed only 436 + 38 bytes. Counts
exclude independent bulk content identities and Engine's disk fingerprint.

The same metadata payload read now hashes 525,363 bytes instead of
1,049,870. Prefix verification remains 474 bytes. Local captures are in
`Build/hash-before-counts.txt` and `Build/hash-after-counts.txt`. Probes
were removed before qualification. These are input counts, not timings.

Win64 Debug passed nine Editor and seven Game targets. Both ran writer,
persistence, packages, bulk containers, Cook, metadata queries and runtime
lifecycle tests. Editor also ran reload and Cook functional tests. Tests
cover corruption before directory parsing and independent range checks
against a regenerated image.

Full and metadata payload reads verify the header and saved image
before consuming the directory. Together these cover all main bytes.
A changed directory, export or thumbnail fails the image check. A producer
that recomputes the image with stale range hashes can pass complete reads.
Independent prefix, range and thumbnail reads must still check their own
digests even if supplied a full buffer. Keep structural validation, inline
and external bulk checks, Cook reuse and exact disk fingerprints unchanged.

## Goal

Avoid extra walks of bytes, values and object paths. Keep the reader
independent of live reflection. Preserve the observable failure and
publication rules in [Object Loading](../../../Runtime/Assets/Packages/ObjectLoading.md).
Keep full reader diagnostics available to validators without requiring every
runtime scheduling decision to wait for full decoding.

## UE 5.8 comparison

Under `Engine/Source/Runtime/CoreUObject/Private` in UE 5.8,
`UObject/Class.cpp` lines 1622–1751 handle redirects during tagged property
loading and restrict them on cooked input. `UObject/LinkerLoad.cpp` lines
979–1008 handle table fixups separately. Durin needs effective imports before
construction, so combine normalization and admission while retaining Archive
consumption and the existing cooked compatibility rules. The longer-term
reference is `Serialization/AsyncLoading2.cpp` lines 5539, 8415, 8855–8905,
9400 and 9704 for imported IDs, header views, export commands and serialization.

`UObject/LinkerLoad.cpp` line 1876 transfers the saved hash from the summary.
The Zen path uses a view of the IO result at `AsyncLoading2.cpp` line 8415.
Durin retains explicit image verification for loose DAST files. The saved
hash excludes two digest fields and cannot replace the raw file digest.

## Implementation Stages

### Stage 1: Combine schema normalization and admission

- [x] Replace the two recursive walks with one export cursor. Bind canonical
  owners before resolving each tag. Preserve stored audit positions, sorting,
  collision detection, removed subtree normalization, deprecated evidence,
  native references and yielding between exports. Skip scalar container sides.
- [x] Exercise aliases inside removed subtrees and collision failures. Verify
  ordinary and private loads, Cook, reload and both Editor and Game using
  [build selection](../../../Agents/BuildAndRun.md) and [test selection](../../../Agents/Testing.md).
  Review the diff and update [Object Loading](../../../Runtime/Assets/Packages/ObjectLoading.md).

### Stage 2: Separate integrity checks by read scope

- [x] After Stage 1 measure bytes hashed by full and partial reads. Specify
  corruption coverage before removing overlap. Preserve disk image identity,
  cooked manifests, save conflicts and independently verified partial reads.

### Stage 3: Review package loading contracts

- [x] Supersede Stage 1's removed-subtree rule. Descendants discarded by
  authored loading cannot affect live values or imports. Skip their reflection
  work in ordinary and private loads. Keep wire checks and cooked rejection.
- [x] Require active identity collisions to fail before PostLoad and publication.
  Keep early version rejection. Check file stamps before construction and
  publication without requiring an additional worker completion probe.
- [x] Cover ordinary and private loading, stale input, retry, Cook and reload.
  Separate strict reader guarantees from runtime scheduling requirements.

### Stage 4: Consume cooked dependencies directly

- [x] After Stage 3 establish which cooked directory entries represent
  required imports. Prove parity at Cook and in fixtures. Keep full reader
  rejection of unused and undeclared dependencies after valid hashes.
- [x] Schedule from validated cooked metadata before building the value tree.
  Preserve manifest identity, index and range checks, safe reference binding,
  failure cleanup and authored removed-field filtering. Exercise shared
  imports, aliases, cycles and malformed input. Measure time to first required
  child submission and cold completion on deep chains.

## Cancelled scope

The Stage 5 experiment to consolidate file generation checks was withdrawn.
It exposed Cook manifest policy through the shared package reader and changed
failure semantics. No changes from that experiment shipped with this plan.

Stages 6–9 were cancelled before implementation. They covered streaming
cooked export serialization, reusing export topology and paths, deferring
thumbnail payloads and scheduling export commands. Their proposed order and
acceptance criteria do not carry over to future work.

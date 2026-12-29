# Package Loading Simplification Plan

Summary: Reduce repeated work in ordinary package loading while keeping format safety, compatibility and publication behavior explicit.

Last reviewed: 2026-12-29

Status: Active
Completed:

## Current Status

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
against a regenerated image. Stage 3 is next.

Full and metadata payload reads verify the header and saved image
before consuming the directory. Together these cover all main bytes.
A changed directory, export or thumbnail fails the image check. A producer
that recomputes the image with stale range hashes can pass complete reads.
Independent prefix, range and thumbnail reads must still check their own
digests even if supplied a full buffer. Keep structural validation, inline
and external bulk checks, Cook reuse and exact disk fingerprints unchanged.

## Goal

Avoid extra walks of bytes, values and object paths. Keep the reader
independent of live reflection. The first change belongs to Engine's private
linker and applies to ordinary reads and private batch preparation.

## UE 5.8 comparison

Under `D:\Programs\UE_5.8\Engine\Source\Runtime\CoreUObject\Private`,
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
  [build selection](../Agents/BuildAndRun.md) and [test selection](../Agents/Testing.md).
  Review the diff and update [Object Loading](../Runtime/Assets/Packages/ObjectLoading.md).

### Stage 2: Separate integrity checks by read scope

- [x] After Stage 1 measure bytes hashed by full and partial reads. Specify
  corruption coverage before removing overlap. Preserve disk image identity,
  cooked manifests, save conflicts and independently verified partial reads.

### Stage 3: Reuse export topology and paths

- [ ] After Stage 2 compare deep and wide fixtures. Share validated outer
  information while rejecting cycles, invalid indices and noncanonical order.

### Stage 4: Consolidate file generation checks

- [ ] After Stage 3 count file probes and remove only redundant checks.
  Exercise replacement during reads, remaps, publication failure and retry.

### Stage 5: Consume cooked dependencies directly

- [ ] After Stage 4 prove directory and effective import parity before
  scheduling cooked imports from the directory. Keep authored removed-field
  filtering and cover shared imports, aliases and cycles.

### Stage 6: Defer thumbnail payloads

- [ ] After Stage 5 measure editor retention. Prove on-demand reads, saved
  thumbnail preservation and failure behavior before changing eager reads.

### Stage 7: Stream cooked export serialization

- [ ] After Stage 6 prototype bounded export archives and compare values,
  defaults, bulk access, versions and peak storage with decoded trees.
  Decide format compatibility before adopting a new representation.

### Stage 8: Schedule export commands

- [ ] After Stage 7 specify create and serialize prerequisites and publication
  boundaries. Require cycle, cancellation, flush and rollback tests and
  scheduling measurements before replacing package-level barriers.

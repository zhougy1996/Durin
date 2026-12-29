# Package Dependency Collection Plan

Summary: Record DAST export dependencies while writing hard references and verify them during value decoding without a second recursive traversal.

Last reviewed: 2026-12-28

Status: Archived
Completed: 2026-12-28

## Current Status

All stages completed. Four focused cases produced ten identical main images
(5,138 bytes in total) before and after the change. Temporary capture probes
were removed. Win64 Debug passed all eight selected targets in both Editor
and Game (linker, writer, persistence, packages, bulk containers, Cook,
metadata queries and runtime lifecycle). Editor also passed package reload
and Cook functional tests. Engine and Sandbox have no remaining calls.

## Baseline

Baseline `4b8be2840` uses `CollectDependencies` after both value passes.
Only CoreDObject calls it. The writer repeats index remapping and name
lookups. The reader builds a second sorted set to compare with the verified
directory. Preserve Engine schema admission, reference inspection, package
hints, load budgets and DAST v19 bytes.

## Local UE 5.8 comparison

Under `D:\Programs\UE_5.8\Engine\Source\Runtime\CoreUObject\Private`:

- `UObject/SavePackage/PackageHarvester.cpp` lines 245–273, 1044,
  1251–1273 and 1443–1457 scope harvested references to each export.
  Explicit preload prerequisites are handled separately at 660–663.
- `UObject/LinkerLoad.cpp` lines 1023–1044 cover reading depends and preload
  tables. `Serialization/AsyncLoading2.cpp` lines 8855–8905 consume
  per-export dependency bundles by create and serialize command.
- Durin already has canonical directory slices. Reuse them for checking
  decoded hard references. Keep exact agreement even for metadata-only
  payload reads. Directory-only reads cannot check unseen values.

## Design

CoreDObject owns the shared route rules. Reuse tag name indices, member
provenance and array or map side during serialization. Container positions
do not distinguish uses. Skip nulls. Authored records distinguish routes
and retain self references. Cooked records omit routes and self edges.
Keep the writer's per-export sorted unique set and package-wide entry limit.
The reader can binary-search its sorted slice and mark seen entries. Check
both unexpected and unused entries after decoding each export. Preserve
invalid index and malformed value diagnostics, hashes and atomic output.
Keep the name freeze pass because it assigns canonical indices before writing.

## Implementation Stages

### Stage 0: Characterize directory and wire behavior

- [x] Check shuffled export and import remapping, aliases, null and self
  references, native and nested paths. Capture baseline bytes for both
  authored and cooked projections. Reject mismatches even after recomputing digests.

### Stage 1: Collect and verify during serialization

- [x] After Stage 0, integrate dependency recording into WriteValue and
  verification into ReadValue. Remove both recursive collection calls and
  the helper. Preserve the four order groups and independent export slices.
- [x] Compare output with the baseline, exercise full and metadata readers,
  and remove temporary probes.

### Stage 2: Qualify package consumers and document the contract

- [x] Follow [build selection](../../../Agents/BuildAndRun.md) and
  [test selection](../../../Agents/Testing.md). Cover codec, persistence, loading,
  cycles, Cook, inventory and prepared reloads. Verify the Game reader
  without editor data. Check Engine and Sandbox callers.
- [x] Review the diff, update package documentation and validate all plans.

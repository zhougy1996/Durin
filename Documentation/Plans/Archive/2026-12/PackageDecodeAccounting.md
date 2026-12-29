# Package Decode Accounting Plan

Summary: Estimate retained linker capacity during DAST metadata decoding and remove the separate recursive budget walk from ordinary package preparation.

Last reviewed: 2026-12-28

Status: Archived
Completed: 2026-12-28

## Current Status

Stage 0 compared the previous recursive formula with the new output using
the same decoded tables. Three fixtures covered registry tags, bundles,
thumbnails, a 1234-element string array, packed storage, maps, nested
structs, references and mixed bulk. Both methods reported 5727, 634414
and 2625 bytes in Editor and 5607, 634390 and 2601 in Game. Raw comparisons
are in `Build/retained-ed-parity.txt` and `Build/retained-gm-parity.txt`.
Removed the temporary reference walk after the comparison.

An initial budget test assumed consumer cancellation prevented publication.
The existing streaming contract allows admitted work to finish. Require a
cold retry and count physical executions after cancellation so a resident
hit cannot mask a leaked charge. The cancellation policy stays unchanged.

The implementation based on `b6afce0fd` removed DecodedStorage and
ValueStorage. Win64 Debug Editor and Game passed PackageWriterContractTests,
PackagePersistenceTests, AssetPackageTests, AssetBulkContainerTests,
AssetCookTests, AssetMetadataQueryTests and AssetRuntimeLifecycleTests.
Editor also passed AssetPackageReloadTests. Only AssetPackageTests changed
after the initial Editor run and its full rerun passed. The other seven
results cover unchanged inputs. No Sandbox caller needed migration.

A budget one byte below retained tables plus directory capacity rejected
the load. At the exact limit the worker reached binding. After cancellation,
two joined requests completed on one cold read at that same limit. Existing
flush coverage passed. The standalone Editor 4 MiB PackageBulkQualificationTests
sample in `Build/retained-qual.txt` took 3.0898 ms for metadata, 5.8162 ms
for first access and 31.5748 ms for save, within the unchanged 500/500/2000 ms
limits. The sample does not establish a speedup.

CoreDObject knows the decoded storage layout. Engine owns admission,
temporary bulk entry storage, limits, priorities, peak reporting and release.

## Local UE 5.8 comparison and decisions

Sources under `D:\Programs\UE_5.8\Engine\Source\Runtime\CoreUObject\Private`:

- `Serialization/AsyncLoading2.cpp` lines 5554–5599 and 5629–5668 size
  aligned work buffers from import, shader and export counts. Lines
  12180–12181 free those buffers. Line 8415 views the IO result as a Zen
  header. Durin instead owns decoded vectors and strings.
- Lines 7621–7651 track pending IO requests and cumulative loaded bytes.
  Neither counter measures live linker capacity. `UObject/Linker.cpp`
  lines 144–158 reports table allocations, including nested lists.
- `Serialization/AsyncLoading.cpp` lines 149–168 declares legacy precache
  controls for unhandled IO. The inspected AsyncLoading2 path does not
  establish those values as a decoded-package budget.

Measure each retained allocation at the point its capacity is known. Keep
the existing estimate including string capacities, vector slack, tag names,
registry bundles and editor thumbnails. Ignore packed scalar scratch,
temporary decode tables, external payloads, allocator overhead and live
objects. Count the temporary bulk directory separately in Engine. Keep the
256 MiB background and 2 GiB flush limits, execution sharing, speculative
admission and existing failure semantics. A retained estimate does not cap
peak transient memory. No wire, allocator or scheduling changes.

## Implementation Stages

### Stage 0: Measure retained storage during decoding

- [x] Add optional metadata read accounting with success-only publication.
  Fold charges into existing decode and validation loops, including nested
  nonpacked elements. Verify parity with the previous capacity formula on
  real decoded tables, including packed arrays and both editor data modes.

### Stage 1: Replace the preparation walk

- [x] After parity, remove Engine's recursive storage helpers. Apply the
  estimate once per execution and preserve the temporary directory charge.
  Check exact limits, failed growth, cancellation, release and flush progress.

### Stage 2: Qualify loading and update the contract

- [x] Follow [build selection](../../../Agents/BuildAndRun.md) and
  [test selection](../../../Agents/Testing.md). Exercise package reader, streaming,
  bulk, metadata and prepared reload consumers in Editor and the shared
  reader and loading tests in Game. Run the existing bulk qualification.
- [x] Document ownership, coverage and exclusions. Check Engine and Sandbox
  callers, review changes and validate documentation and plans.

# Single-Pass Package Capture Plan

Summary: Capture each saved export once into detached linker tables and leave disk ordering to the package format.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

Stages 0–2 shipped in `0eb8a6d10a`. Engine and Sandbox consumers were checked.
Cook preparation covers the frozen candidates. Unreachable candidates in
filtered Cook no longer fail serialization or contribute data because their
serializers never run. Preparation failures still abort capture.

Before and after the switch, `CaptureOrderDoesNotChangeTheEncodedPackage`
produced matching XXH3-128 low words for Delta (`20afab7b2100ed53`),
Complete (`f068dbf58a463d4a`), Cook (`4671e42e6fcb1ce6`) and the 300 KiB
companion (`f354c96b931f3489`). Temporary probes counted six Delta visits
and three each for Complete and filtered Cook across three referenced
objects. The permanent test compares both byte streams in full across
different object orders and reads back the package and directory.

Stages 3–4 removed Delta discovery and replay. Temporary counters on the
same three retained objects now showed three visits in each mode, including
filtered Cook. A Delta export with a 32,768-element native array also ran
its serializer once. All four Stage 0 byte digests above matched. The probes
were removed before the final regression run.

Windows MSVC, Win64-Debug-DurinEditor with managed Ninja 1.13.2 passed
`build all`. The test targets below ran together (1,052 cases passed). The one
skipped scene reopen case then passed in a separate process with
`DURIN_ASSET_REOPEN_ROOT` pointing to a fresh SceneImportTests run
retained with `DURIN_TEST_KEEP_WORK=1`. No skips remain in this selection.

- PackagePersistenceTests, CoreObjectTests, AssetPackageTests,
  CookFunctionalTests, PackageWriterContractTests
- AssetPackageReloadTests, AssetRuntimeLifecycleTests, TextureImportWorkflowTests,
  MaterialCompilerTests, MaterialRuntimeTests, SceneImportTests

## Goal

Keep live object selection, Delta decisions and reference resolution in
CoreDObject. Keep target preparation and redirect policy in Engine. Preserve
the [package format](../../../Runtime/ObjectSystem/PackagePersistence.md), publication
boundary and GameThread capture. Remove the per-visit schema transcript and
the requirement that two serializer runs agree. Single pass counts live
export serialization only. Default comparisons, PreSave, platform preparation,
build dependency events and detached encoding have distinct purposes.

## Implementation Stages

### Stage 0: Establish output and failure boundaries

- [x] Audit Engine and Sandbox consumers of capture order, discovery flags,
  diagnostics and save hooks. Record deterministic authored Delta, Complete
  and Cook fixtures including main and external bytes, directory dependencies
  and reload results. Compare equivalent packages built in different orders.
- [x] Replace artificial pass drift probes with malformed single-call cases.
  Cover duplicate fields and canonical keys, invalid shapes, limits, broken
  payloads and references, late selection changes and unchanged prior output
  on failure. Preserve independent AssetTools discovery tests.
- [x] Characterize omitted default references, custom versions, Bulk and
  ordinary weak references preceding hard imports. Preserve dependency and
  weak binding semantics. Resolve any intentional change to omitted payload
  validation or unreachable Cook diagnostics before changing those paths.

### Stage 1: Give disk ordering and bulk layout to the format writer

- [x] After Stage 0 use local export indices and Outer links in capture.
  Remove capture path sorting and its export permutation. Check direct
  linker consumers, top-level metadata, thumbnails and generated packages.
  Keep a valid, resolvable linker before encoding.
- [x] Let `PackageFormat.cpp` own canonical disk order, index remapping,
  alignment offsets and aggregate segment limits. Retain source integrity,
  storage policy and allocation bounds. Verify stable bytes and diagnostics
  through both file and memory saves, including invalid detached input.

### Stage 2: Collect Complete and Cook exports once

- [x] After Stage 1 build each export directly from the current archive
  scopes. Intern hard imports by path and derive package dependencies from
  them. Resolve optional authored weak uses after all hard imports are known
  using stable locations or a detached value walk. Never keep pointers into
  growing vectors. Preserve shared logical roots and Cook weak edges.
- [x] Start filtered Cook from all eligible top-level exports. Schedule
  referenced local targets and their Outer chains once, assigning indices
  before processing cycles. Keep all candidates for authored and retained
  editor data modes. Keep platform preparation on the frozen candidate set.
  Ensure only reached exports contribute imports, versions and payloads.
- [x] Check frozen identities, selection flags and package state around
  callbacks and before publication. Test weak-only targets, cycles, nested
  Outers, redirects, unreachable contributions and cancellation. Confirm
  removal of prune-and-reharvest with temporary instrumentation.

### Stage 3: Select Delta fields without a replay cursor

- [x] After Stage 2 move reflected field policy to selection and scope close.
  Derive required descendants and reference-bearing fields from reliable
  property information. Fall back to visiting uncertain subtrees locally.
  Keep native fields complete, preserve Forced intent, paired defaults,
  type-relative container elements and custom identity diagnostics.
- [x] Collect dependencies of omitted fields where required without copying
  payloads or replaying the export. Verify default-only versions, hard and
  weak template remapping, nested AlwaysSerialize, empty patches, canonical
  maps, packed arrays, signed zero and unchanged Bulk. Check reload after a
  default changes and compare Stage 0 fixtures.

### Stage 4: Remove replay contracts and validate consumers

- [x] After Stage 3 delete the unused harvest schema, cursor jumps, count,
  key, reference and bulk transcripts, pass comparison errors and field
  validation bypass. Check remaining discovery and map comparison users
  before removing shared APIs. Keep sibling uniqueness and structural checks
  active on the writing archive. Update [serialization](../../../Runtime/ObjectSystem/Serialization.md)
  and package contracts alongside their implementation changes.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Cover PackagePersistenceTests, AssetPackageTests, CookFunctionalTests,
  PackageWriterContractTests and consumers identified in Stage 0. Check
  byte stability, registry projections, async publication and readback.
  Use temporary counters on large containers and pruned Cook graphs to
  confirm one live serialization per retained export without making callback
  counts a permanent test contract. Record evidence and remaining skips.

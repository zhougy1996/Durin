# Deferred BulkData Validation Plan

Summary: Stop scanning external .dbulk payloads during ordinary package loading and verify each DAST field when its bytes are consumed.

Last reviewed: 2026-12-28

Status: Archived
Completed: 2026-12-28

## Current Status

Stage 0 completed on `34b30a457` using Win64 Debug Editor. Temporary IO
probes recorded successful scanner and dispatch offsets and sizes in
`Build/bulk-before-io.txt`. The 4 MiB field cost 4 MiB at each of load,
access and save. Two fields of 262145 and 524291 bytes separated by 15 bytes
cost 786451 bytes at each cold load, partial restore, async reload and unused
prediction. The separate field reads started at offsets 0 and 262160.
`Build/BulkV19` holds the original CookedRawField fixture and manifest.

Runtime attachment, eviction and save live in BulkData.cpp. Texture cooked
installation and mesh render/collision updates consume sync and async fields.
Editor source reads use the editor snapshot. Raw subranges remain transport
operations. Direct fixture attachments occur in BulkDataTests and
CookedMeshLoadManagerTests. No direct Sandbox callers were found.

Stages 1 and 2 separated metadata binding from strict registration. Editor
and runtime verify each stored field before delivery. Runtime copies and
eviction retain the digest. Tests cover short results, retry after repair,
pending replacement, unloaded save, strict reuse and corrupt padding.
The Stage 1 Editor run passed AssetPackageTests, AssetCookTests and
CookedMeshLoadingTests with the original scanner still enabled.

The post-change trace in `Build/bulk-after-io.txt` measured zero companion
payload bytes for the 4 MiB load and each two-field admission above. First
access and save each still read 4194304 bytes for the 4 MiB fixture. The
two independent reads remained 262145 bytes at 0 and 524291 at 262160.
These counts measure successful application reads, not OS cache misses.
Temporary probes were removed.

Win64 Debug Game loaded independent copies of the Stage 0 v19 fixture.
The good async result matched all 262145 bytes of 0x5a. Changing the first
byte before startup preserved attachment and produced SegmentDigestMismatch
on reload. See `Build/bulk-v19-result.log`. The original companion SHA-256
was `B0630119A35D42DF473390BEBF77BC16837F0590058D3BE38B538BD5DC5E3415`.

Stage 3 passed on the implementation based on `34b30a457`. Win64 Debug Editor
and Game passed AssetPackageTests, AssetBulkContainerTests, AssetCookTests,
AssetRuntimeLifecycleTests, CookedMeshLoadingTests and AssetMetadataQueryTests.
Editor also passed AssetPackageReloadTests and TextureTests. The first Editor
run exposed stale load-time assertions in the package and texture suites.
Both passed after testing bad extents at load and corrupt source bytes at
access, including invalid texture mips and a fresh missing-file load.

Two standalone Editor runs of PackageBulkQualificationTests with `--report`
passed the original 500/500/2000 ms limits. The 4 MiB metadata load, first
access and save samples in ms were 2.5633/3.4721/23.9475 and
3.5457/5.8128/35.6639. See `Build/bulk-qual1.txt` and `Build/bulk-qual2.txt`
for full CTest output. These are fixture checks, not a latency baseline.

## Goal

For a package whose serializers and PostLoad do not request external bytes,
ordinary sync load, async load, speculative preparation and partial restoration
must read **zero payload bytes** from `.dbulk`. File metadata queries and leases
remain necessary. Reading field A verifies exactly A's stored bytes before
use. A corrupt, unused field B cannot block A. A full audit still rejects B,
nonzero padding and a wrong segment digest.

Apply this to authored and cooked loose DAST v19 packages. Keep the wire
format, manifest, package identity, public loading entry points, scheduler
and placement rules. Exclude IoStore, memory mapping, subfield streaming,
new caches, optional companions and changes to residency policy.

## Evidence and selected design

### UE 5.8 comparison

Reviewed local UE 5.8.2 CL 56702186 at
`D:\Programs\UE_5.8\Engine\Source\Runtime\CoreUObject\Private`.
The following paths are relative to that directory.

| Source and symbol | Behavior relevant to Durin |
| --- | --- |
| `Serialization/AsyncLoading2.cpp:3259`, `SerializeBulkData` | Reads metadata, consumes inline bytes and assigns the external chunk from `PackageIdToLoad`, segment and cooked index. Memory mapping can fall back to making data resident. |
| `UObject/LinkerLoad.cpp:7943`, `FLinkerLoad::SerializeBulkData` | Attaches lazy bulk when the archive allows it. Inline and non-lazy paths can read immediately. |
| `Serialization/BulkData.cpp:1583,1626`, `CreateStreamingRequest` and `TryLoadDataIntoMemory` | Separates requesting a byte range from making a payload resident. |
| `Serialization/EditorBulkData.cpp:142,2037,2451`, `IsDataValid` | Checks raw size and, for a real payload ID, content identity on materialization and save. |

Adopt the separation between attachment and consumption. Durin independently
requires verification of each external DAST field on materialization. UE's
chunk storage and editor raw hashes do not define the Durin digest domain.

### Baseline read path at `34b30a457`

1. Engine `PackageRead.cpp` takes a main and companion lease, records stamps
   and calls `TaggedPackage::DecodeLinker` with `bResourceBackedBulk`.
   CoreDObject `PackageReader.cpp` already decodes the main file through
   `ReadPackageMetadata`, checks inline hashes, aligned range progression
   and final coverage, and keeps `BulkContentHash` for external values.
2. `FPackagePreparation::Prepare` collects nested entries and calls
   `FValidatedLoosePackage::Prepare`. In `PackageResource.cpp` this acquires
   another lease and calls `ValidateLoosePackageGeneration` before registration
   can reuse a handle. The worker reads the entire segment in 64 KiB blocks,
   hashes the segment and each field, and checks zero padding.
3. `FLoosePackageResource::DispatchRange` opens the file again on demand.
   It protects extent, cancellation and lifetime. Earlier hashing cannot
   establish the contents of a later same-size read.
4. `AssetPackageLoadArchive.cpp` already forwards `Value.ContentHash`.
   `EditorBulkData.cpp` checks the returned field. `FBulkData::Serialize`
   drops the hash on external attachment. Its synchronous read, asynchronous
   reload and save of an unloaded field need the same check. Without it,
   save can assign a fresh digest to corrupted input.

### Validation boundaries

| Owner and operation | Required behavior |
| --- | --- |
| CoreDObject main reader | Preserve main hashes, inline bytes, descriptor bounds, overflow, alignment, canonical offsets and coverage. Never require external bytes for metadata decoding. |
| Engine loose admission | Check companion presence and extent, digest presence, field limits, supported placement and storage metadata, including nested or skipped fields. Keep file leases, stamps, source mapping checks, cooked manifest agreement and partial restore identity. |
| Engine field access | Compare returned size and XXH3-128 of the complete stored field with the descriptor before exposing bytes, installing residency, decoding, uploading or saving. Check again after eviction. A resident read needs no disk access. |
| Raw resource IO | Preserve bounded arbitrary ranges, including ranges inside a field. A subrange cannot prove a whole-field digest. Keep `FPackageResourceRange` independent of content identity. |
| Full validation | Retain segment digest, every field hash and zero padding for explicit validation, full inspection, direct strict registration, prepared snapshots and revalidation, reload transactions, Cook verification and explicit catalog admission. Preserve metadata-only registry scans. |

The stored field is the unit DAST can independently verify. Hash compressed
source bytes before family decoding. A texture's decoded hash, a payload GUID,
`FPackageId`, file stamps and a segment digest cannot replace this check.
No background scan follows successful attachment.

### Observable failure contract

- Missing required companions, changed extents, malformed descriptors and
  invalid main data still fail before construction. A source change observed
  during preparation or before commit retains existing stale-generation errors.
- Same-size corruption already present at admission can remain undetected
  until access, including during partial restore. Keep the original main
  digest and matching resource path, extent and declared segment digest.
  Preserve surviving objects and never replace their handle on failed restore.
- A demanded bad field returns a typed error with offset, size and expected
  and actual identity where available. No invalid bytes reach a successful
  future, resident allocation, derived output or save. A required read whose
  error propagates through serialization or PostLoad fails that load. After
  publication, report failure to the consumer and leave other fields usable.
  Keep existing retry, cancellation, retirement and shutdown behavior.
- A padding-only mutation or wrong whole-segment digest with intact fields
  is detectable by strict verification. Ordinary field success makes no
  claim about unread bytes. Publication of a full verified artifact must
  still check the complete output.

## Implementation Stages

Follow [build selection](../../../Agents/BuildAndRun.md) and
[test selection and result reuse](../../../Agents/Testing.md#choose-execution).
Search Engine and Sandbox source and tests from `Durin.dworkspace` for every
changed API. Migrate affected consumers together. Record tested revisions,
presets, selections and evidence in Current Status.

### Stage 0: Establish the read baseline and consumer inventory

Start from the current loader. Exit with a reproducible byte trace and a
consumer list before changing validation order.

- [x] Trace `TryAttach`, `FBulkDataMetadata`, `ReadRange`, `ReadRangeAsync`,
  `GetPayload`, `ReloadAsync`, save capture and resource registration.
  Include texture source inspection, cooked texture installation, static mesh
  render and collision data, custom archives and synthetic test resources.
  Identify consumers that require payloads during PostLoad.
- [x] Use a narrow test fixture or file IO trace covering both sequential
  validation and range dispatch, including async IO. Attribute successful
  byte counts and offsets to the companion file. A range-only counter would
  miss today's scanner. Separate fixture creation, admission, access and save.
- [x] Capture the existing 4 MiB lazy fixture and a two-field fixture with
  unequal sizes and nonempty padding. Record cold load, first read, unload
  and reread, partial restore and unused prediction. Keep raw samples under
  `Build/`. Do not infer IO from elapsed time or `IsMemoryResident()`.
- [x] Preserve a pre-change cooked v19 fixture with external runtime fields,
  its registry, manifest and checksums for Stage 3. Use separate copies for
  destructive corruption tests. Confirm the fields actually use external
  placement and identify when the family requests them.

### Stage 1: Verify external fields at every consumption boundary

Depends on Stage 0. Keep the eager scan until these tests pass so there is
no interval with unchecked runtime delivery.

- [x] Carry the expected hash from `FArchiveBulkDataValue` into runtime
  field metadata through copy, eviction and retry. Reject missing DAST
  identities. Require an expected digest on external field attachments and
  update direct fixtures, including cooked mesh tests. Detached and inline
  values retain their own rules. Clear obsolete identity on writable detach.
- [x] Share a small Engine-private result validator between editor and runtime.
  Reuse the editor check. Verify size before hashing outside field locks.
  Preserve original transport errors. Validate in `AcquireRead`, the existing
  `ReloadAsync` transform and unloaded save capture. Return the checked result
  from the transform even on size mismatch. Reuse a verified digest when
  saving unchanged bytes. Avoid an extra task, read or full-field copy.
  Keep the result bound to the state captured at submission so replacement
  or retirement cannot install stale bytes into a different field.
- [x] Mutate a field after attachment without changing file length. Exercise
  sync, async, save, editor snapshot, copy, retry and eviction. Require one
  terminal result, no successful corrupt buffer, and no replacement of good
  output. Keep cancellation and retirement distinct from corruption. Verify
  raw partial ranges and owned memory resources retain their contracts.

### Stage 2: Remove the ordinary segment scan

Depends on Stage 1. Exit when the loader can publish dormant fields without
payload IO and strict entry points still reject corrupt closures.

- [x] Split metadata admission from `ValidateLoosePackageGeneration`.
  Replace the full-validation token on the live path with a metadata-only
  binding backed by the existing preparation lease. Share registration,
  matching, replacement and withdrawal logic with strict
  `RegisterLoosePackage`. Its public contract still requires the full pass
  even on reuse. Keep `FPreparedPackageResource` snapshots independent.
- [x] Initially retain `CollectBulkEntries` and
  `ValidatePackageBulkDataMetadata` where required for Engine placement and
  limits. Remove duplicate traversal only after proving equivalent checks
  for nested, removed, mixed inline/external and forced-inline cooked fields.
  Charge temporary entry storage. Drop the scan-only scratch reservation
  from ordinary reads and keep it on strict paths. Preserve read limits,
  speculative cancellation, source checks and cycle publication.
- [x] Replace `AfterBulkValidation` with a preparation gate after metadata
  binding. In `ReplacementDuringBulkPreparationRejectsGenerationAndReleasesLease`
  retain stale rejection and lease release. The next stable load must discover
  the bad bytes on access. In `PartialReloadRequiresOriginalMainAndBulkImages`
  separate actual generation mismatches from same-size content corruption.
  Keep the dirty survivor, failed PostLoad and retry assertions.
- [x] Prove zero companion payload bytes for dormant loads and partial
  restore. Reading A must request only its interval, with B and padding
  untouched. Corrupt B independently, then padding alone. Verify demand
  failure for B and strict rejection for each mutation. Exercise missing,
  truncated and oversized segments, inline-only packages and changed stamps.

### Stage 3: Qualify consumers and close the contract

Depends on Stage 2. Exit with the measured byte counts, consumer evidence
and updated runtime contracts.

- [x] Run affected ordinary targets including AssetPackageTests,
  AssetBulkContainerTests, AssetCookTests, AssetRuntimeLifecycleTests and
  CookedMeshLoadingTests. Cover Editor partial restore and AssetPackageReloadTests.
  Exercise Game without editor data against an unchanged cooked v19 fixture
  containing external runtime bulk. Verify a good payload and a same-size
  corrupt payload through consumer completion, including texture and mesh
  failure paths. Check that an unused prediction does no payload IO.
- [x] Repeat Stage 0 with matching fixtures and separate explicit consumer
  reads from admission. Run the existing 4 MiB PackageBulkQualificationTests
  under the [timing qualification rules](../../../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents)
  to guard against moving excessive work to first access or save. Preserve
  its thresholds and record raw sample locations. No Bistro timing gate.
- [x] Update [bulk ownership](../../../Runtime/ObjectSystem/BulkData.md),
  [object loading](../../../Runtime/Assets/Packages/ObjectLoading.md),
  [streaming budgets](../../../Runtime/Assets/Packages/AssetStreaming.md) and
  [package validation](../../../Runtime/Assets/Packages/AssetPackages.md).
  Replace misleading validation trace labels, remove temporary probes and
  follow the [plan completion workflow](../../AGENTS.md#archive-workflow).

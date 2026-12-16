# DAST V15 Package File Summary Plan

Summary: Replace the DAST envelope and section directory with a package file summary, unify decoded metadata ownership and migrate the workspace to V15.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stages 12A through 12F are complete.

Stage 12F reuses the operation's Linker tables for catalog admission,
inspection, Cook dependency filtering, relocation and reference rewrites.
Cook resolves tagged targets without building a reference index. Editor
indexing still uses the reflected inspection. Rewritten output and separate
disk reads are validated independently. No cross-operation cache was added.

Validation used the working changes on e3f3f7d22, Windows MSVC Debug. The
editor all target and both Game receipts built. The 855 passing native cases
covered PackageWriterContractTests, PackageLinkerContractTests,
PackagePersistenceTests, the asset-package domain, TextureTests,
AssetCookTests, CookFunctionalTests, AssetMetadataQueryTests,
EditorAssetWorkflowTests, ThumbnailTests, CookedMeshLoadingTests,
AssetReferenceStoreTests and MaterialCookTests. These include removed-field
dependencies, combined relocation and redirect resolution, Registry
bootstrap, cooked primary asset loads and external bulk. Cooked loading was
exercised by the native suites.

Sandbox and RoadWeaver passed asset checks (33 and 15 packages, no resaves)
and clean and incremental Cooks (10/10 and 31/32 hits). All 55 manifest
records and 42 Registry rows were checked against output files, including
header and payload hashes and bulk bindings. All 42 packages, five bulk
companions, both Registry indexes and CookState files matched the 12D
baseline byte for byte. Manifest differences were confined to the record
hash and digests for RuntimeCook.json and ExportEvidence.json, reflecting
changed build, receipt and host information.

All 39 tracked
packages, including three cooked test fixtures, use V15. Eight raw bulk
companions remain byte-identical. The V14 baseline is available at 3118052e5
and locally under `Build/Stage12E/V14` with `Build/Stage12E/SHA256.txt`.

Stage 12E checked each table against its V14 source before replacement.
Names, Registry records, imports, exports, custom versions, tagged values,
thumbnail tables and images matched byte for byte after accounting for
framing. A temporary native test decoded each staged package by mounted
path, then verified stable main and bulk bytes on a second canonical write.
The test, converter and unused Core BinaryEnvelope implementation and tests
were removed. The existing Registry cache version check rejects V14 caches.
Cook recomputes source fingerprints from the changed package bytes.

Stage 12E validation used the working changes on 3118052e5, Windows MSVC
Debug. The editor all target and both Game receipts built. The 955 native
passes covered the 12D suites plus CoreUtilityTests and TextureTests,
excluding the temporary corpus test. Asset checks passed in Sandbox (33)
and RoadWeaver (15) with no resaves recommended.

Stage 12D uses `FPackageFileSummary` to locate all tables. Discovery ends
at `ImportOffset`. Full reads verify the object payload and selective
thumbnail reads verify requested images independently. Linker, Registry
and save results share the metadata model introduced in 12C.

Stage 12D validation used the working changes on 7aeaba9a8, Windows MSVC
Debug. The editor all target and both Game receipts built. The 674 native
passes covered the 12C suites plus ThumbnailTests and CookedMeshLoadingTests.
Using temporarily staged V15 copies, Sandbox and RoadWeaver passed asset
checks (33 and 15 packages) and fresh and incremental Cooks (10/10 and
31/32 incremental hits). All 42 cooked packages and five bulk files matched
the separately converted Stage 12C outputs byte for byte. Original file
hashes were verified after restoration.

Stage 12C validation used the working changes on 602387040, Windows MSVC
Debug. The editor all target and both Game receipts built. The 605 passes
covered PackageWriterContractTests, PackageLinkerContractTests,
PackagePersistenceTests, the asset-package domain, AssetCookTests,
CookFunctionalTests, AssetMetadataQueryTests and EditorAssetWorkflowTests.
Sandbox and RoadWeaver passed compatibility audits (33 and 15 packages).
Their non-incremental Cooks produced 42 main and five bulk files identical
by relative path and bytes to the Stage 11C outputs. These checks cover V14.

Stage 12B validation used the working changes on 19c7bbbbe, Windows MSVC
Win64-Debug-DurinEditor. All 37 PackageWriterContractTests passed, including
two V15 summary cases and the existing V14 suite. The fixtures append
synthetic ranges at actual offsets.

## Goal

Make CoreDObject's `FPackageFileSummary` the sole description of the file
layout. Preserve tagged properties, bounded discovery, selective thumbnail
reads and external bulk binding. Keep one supported format after conversion.
The current contracts are [Asset Packages](../../../Runtime/Assets/Packages/AssetPackages.md)
and [Versioning](../../../Runtime/ObjectSystem/Versioning.md).

## Stage 0: Resolve the wire layout before implementation

- [x] Use a 108-byte little-endian summary. Eleven uint32 fields hold the
  DAST tag, V15 version, main file size, Registry, Imports, Exports, Values,
  thumbnail table and image offsets, external bulk size and export count.
  Absolute offsets fit the 1 GiB file limits. Names start at byte 108.
  Each range ends at the next offset or EOF. Zero both thumbnail offsets
  when absent. The Imports offset is the bounded discovery extent.
- [x] Store four XXH3-128 hashes in bulk, payload, thumbnail table and header
  order, low word first. Hash external bytes separately. Hash Imports through
  the end of Values, then the optional thumbnail table separately. Absent
  bulk and table use zero hashes. The header hash covers the first 92 bytes
  and Names through Registry, excluding its own 16 bytes. The table carries
  each image digest. The exact file fingerprint remains independent.
- [x] Export count belongs to the summary for discovery and full reads.
  Keep name and import counts with their tables and custom versions at
  the start of Values. Derive image extent from file size. Only a fixed
  prefix is needed to bound reads. Verify the header before consuming
  catalog data and check each accessed range before decoding it.

## Implementation Stages

### Stage 12A: Audit the envelope, directory and section hashes

- [x] Trace ordinary loading, saving, Registry discovery, thumbnails and Cook.
  The V14 prefix is parsed four times on the disk Registry path. The directory
  permits only five fixed entries or seven with thumbnails. The fixed prefix,
  format header and directory consume 336 or 432 bytes.
- [x] Check hash coverage. Sum the declared header lengths and the first three
  section sizes across tracked V14 main files and the two non-incremental
  Debug Cook outputs under `Build/Stage11C`. Registry, Names and Imports
  are hashed both together in the header and individually.

| Corpus | Main files | Header bytes | Bytes hashed twice within header validation |
| --- | ---: | ---: | ---: |
| Tracked assets | 39 | 72,072 | 58,968 |
| Sandbox and RoadWeaver Cook outputs | 42 | 92,818 | 78,706 |

These are byte counts. Neither sample contains embedded thumbnails. Use
dedicated fixtures for selective reads. No timing improvement is claimed.

- [x] Compare UE 5.8 `CoreUObject/Public/UObject/PackageFileSummary.h`,
  `CoreUObject/Private/UObject/SavePackage2.cpp` and
  `AssetRegistry/Private/PackageReader.cpp`. Follow UE's explicit offsets
  and shared summary type. UE's editor `SavedHash` covers the saved range
  up to the payload trailer when present. Durin needs independent header
  validation for bounded scans. V14 Registry records resolve through Names
  alone, so discovery can skip Imports even though UE reads more tables.

### Stage 12B: Define and serialize FPackageFileSummary

- [x] After Stage 0, implement one symmetric summary serializer in CoreDObject.
  Record actual offsets while writing and finalize the summary once. Replace
  the format GUID, feature dispatch, reserved fields and generic section slots
  with the package tag, version and explicit table locations.
- [x] Start with Summary, Names, Registry, Imports, Exports, tagged values
  and optional thumbnail table and images. End discovery after Registry.
  Keep external bulk extent and digest in the summary and retain per-resource
  content identities. Preserve the separate `.dbulk` file.
- [x] Verify summary round trips with and without thumbnails. Reject invalid
  versions, overflow, truncation, overlapping ranges and out-of-budget reads
  before allocating from file counts. Keep V14 usable for conversion.

### Stage 12C: Unify Linker and Registry metadata ownership

- [x] With the summary defined, replace the current `FPackageSummary`.
  Keep mounted path identity on the Linker. Give top-level assets and each
  dependency list one owner. Convert serialized export IDs at the I/O boundary.
- [x] Retire duplicate `FPackageRegistryData` and `FPackageAssetRegistryData`
  representations. Let full and metadata-only reads return their Linker
  without `OutRegistry`. Preserve the optional normalized save projection
  and independent Registry scan without constructing an object graph.
- [x] Check that loading can bind bulk before object construction and that
  inspection, relocation and reference rewriting use the same decoded records.
  Validate export topology once against the actual exports.

### Stage 12D: Integrate V15 reading and writing

- [x] Use 12B and 12C in save, load, inspection, Registry, selective thumbnails,
  fingerprints and Cook. Replace both direct prefix reads and hard-coded size
  limits in `CookCoordinator.cpp`. Cover fresh and incremental Cook paths.
- [x] Verify bounded discovery without Imports or Values, full-load rejection
  of damaged object data, independent thumbnail reads, bulk mismatches and
  canonical tagged round trips. Exercise malformed data with recomputed hashes
  so structural checks are tested independently.
- [x] Prepare a one-time V14 conversion path. Keep it isolated from normal
  version selection. Prove a sample conversion before replacing tracked files.

### Stage 12E: Convert all workspace assets and retire V14

- [x] Inventory tracked packages and companions again. Capture a recoverable
  V14 baseline and compare V15 outputs before replacement. Verify asset paths,
  classes, flags, custom versions, references, management metadata, property
  values, thumbnail contents and bulk payloads. Compare semantics across
  versions and byte stability on repeated canonical V15 writes.
- [x] Convert the workspace once. Remove V14 code, migration helpers, old
  directory diagnostics, section rehash helpers and layout-only tests.
  Confirm no remaining consumers before deleting Core's BinaryEnvelope
  implementation, dedicated tests and target registrations. Keep binary
  readers and writers. Invalidate incompatible cached projections.
- [x] Verify all tracked packages open in V15 alone. Update the owning
  runtime documents to describe the implemented format and version policy.

### Stage 12F: Remove remaining redundant decodes and verify integration

- [x] Trace Inspect, reference extraction, Cook, relocation and rewrite after
  conversion. Reuse tables within one operation on unchanged bytes. Preserve
  independent disk revalidation and reads after a rewrite. Avoid a global cache.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Validate the editor all target
  because Core public headers and test targets change. Build both Game
  receipts to cover editor-only stripping. Run affected package, Registry,
  bulk, thumbnail, reload, editing and Cook suites.
- [x] Audit Sandbox and RoadWeaver, run clean and incremental Cooks and check
  the resulting catalogs, dependencies, bulk bindings and cooked loads.
  Record revision, selections, results and remaining exceptions here.

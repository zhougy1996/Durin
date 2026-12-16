# Package Schema Types Plan

Summary: Remove redundant type copies during capture and resolve nested Struct values through the stored schema.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Both stages shipped together. [Asset Packages](../../../Runtime/Assets/Packages/AssetPackages.md)
describes the stored schema lookup for sparse Struct fields. DAST v13 remains
unchanged and no assets required resaving.

## Goal

Keep the DAST v13 layout, type IDs, top-level tag types and container types.
Use existing schemas and load bindings without a new cache. Preserve validation
of on-disk types, baseline semantics and serialized name fixups.

## Implementation Stages

### Stage 9A: Remove duplicate capture types and opaque tag payloads

- [x] Collect ordinary save types from schemas, expand fields once and remove
  the unused tag byte buffer and its rejection path.
- [x] Verify deterministic writer output and exact re-encoding of loaded packages.

### Stage 9B: Resolve nested fields from stored schemas

- [x] After 9A, remove per-value field type vectors and the positional fallback.
  Use named fields in capture, encoding, decoding, name fixups and loading.
- [x] Verify sparse fields, renamed fields, dependency traversal, overrides,
  metadata reads and Cook. Check the v13 corpus for byte compatibility.
- [x] Run an incremental all build because both exported value layouts change.
  Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  guidance for runtime and consumer coverage. Update package documentation.

## Validation

On 2026-12-15 the Win64-Debug-DurinEditor all build passed with the changes
on top of b01a5af44. The following 12 targets passed 906 tests in total.

- PackageWriterContractTests, AssetPackageTests, PackagePersistenceTests,
  PackageRegistryContractTests, AssetCookTests and CookFunctionalTests.
- MaterialPackageTests, EditorAssetWorkflowTests, PrimaryAssetTests,
  AssetMetadataQueryTests, TextureTests and StaticMeshTests.

A one-off read-only round trip reproduced the main and bulk bytes of all 39
distinct packages both with the decoded type table and with it cleared.
DevTool asset checks found all 33 Sandbox and 15 RoadWeaver packages compatible,
including shared packages. Neither project reported stale packages or suggested
resaves.

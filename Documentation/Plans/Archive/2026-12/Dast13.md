# DAST v13 Plan

Summary: Store Bulk metadata with each value and migrate authored and fixture packages.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

All 39 tracked packages were converted, including the three cooked texture
fixtures. The offline converter compared decoded linker tables after rebuilding
the name table, normalizing the version and discarding legacy inline offsets.
All v13 packages re-encoded byte-identically and all eight external files
matched the originals. The temporary reader and conversion entry point were
removed. The current [package format](../../../Runtime/Assets/Packages/AssetPackages.md#file-summary-and-tables)
and [payload layout](../../../Runtime/ObjectSystem/BulkData.md#dast-v13-authored-placement)
are documented in their owning domains.

The Win64-Debug-DurinEditor all build and 960 tests passed on the final runtime
and fixture changes based on 0ddb3775c. Coverage included PackageWriterContractTests,
PackageRegistryContractTests, PackagePersistenceTests, AssetPackageTests,
AssetCookTests, CookFunctionalTests, PrimaryAssetTests, AssetMetadataQueryTests,
TextureTests, StaticMeshTests, MaterialPackageTests, EditorShellTests and
EditorAssetWorkflowTests. Read-only asset checks found all 33 Sandbox packages
and all 15 RoadWeaver packages compatible, including shared mounts. Neither
check recommended a resave.

## Goal

Use one encoding traversal for property order and Bulk placement. Keep the
external payload sibling and metadata-only reads. Retire the v12 reader after
offline conversion. Rebuild generated Cook outputs from the new source assets.

## Implementation Stages

### Stage 1: Inline Bulk metadata and migrate packages

- [x] Replace the directory and handles with per-value descriptors, inline bytes
  or external offsets. Drop main-only writing and redundant pre-sorting.
- [x] Compare decoded v12 and v13 packages, check external payload preservation,
  update fixtures and remove temporary conversion code.
- [x] Validate writer, reader, persistence, Registry, asset and Cook consumers
  following [testing](../../../Agents/Testing.md) and [build](../../../Agents/BuildAndRun.md).
  Update package documentation and validate the plan.

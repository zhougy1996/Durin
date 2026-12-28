# New Package Publication Plan

Summary: Register private new packages through CoreDObject without reference migration or replacement retirement.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P3 of [Asset Production and Persistence](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md)
is complete. The control is P2 at `6594c265a`.

## Goal

Retain private staging, final destination checks and session-wide acceptance.
Restrict replacement to existing identities. Notify only after all new paths
are visible and release every reservation on rejection.

## Ownership

UE 5.8 `Developer/AssetTools/Private/AssetTools.cpp` creates a package and calls
`FAssetRegistryModule::AssetCreated` for a successful asset (1780–1797).
`Runtime/CoreUObject/Private/UObject/PackageReload.cpp` separately tracks
referencers for reload. Durin follows that separation while keeping its
private batch until all bindings and mapped materials are validated.

- CoreDObject owns [registration](../../../Runtime/ObjectSystem/GarbageCollection.md#controlled-graph-replacement).
  Only incoming hierarchies, registry entries and root names participate.
  The registry detects duplicates. Notification paths are copied before
  commit so a callback can change the caller's selection safely.
- DurinEd checks mounted destinations including uncatalogued package files
  and bulk companions. These checks do not lock storage through a later save.
  AssetTools uses replacement only with a live prior generation.
- Scene preparation retains ownership until acceptance. The old busy wait,
  replacement budget override, material replacement participant and retirement
  step are gone from creation. P4 still owns partial publication and recovery.

## Implementation Stages

### Stage 0: Separate fresh registration from replacement

- [x] Give CoreDObject a game-thread registration operation with local validation.
- [x] Migrate scene and factory creation. Keep replacement for overwrite and reload.
- [x] Exercise disjoint progress, conflict, cancellation, visibility and actual
  reference migration. Follow [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) guidance. Require zero global reference scans
  on the [P0](AssetProductionBaselines.md) scene, with CPU load samples.

## Verification

Release DurinEditor, 2026-12-27. The targeted suite covers CoreObjectReplacementTests,
CoreObjectTests, AssetMetadataQueryTests, AssetPackageTests, AssetPackageReloadTests,
SceneImportTests, EditorOperationTests, EditorObjectTests, EditorAssetWorkflowTests,
TextureTests, TextureImportWorkflowTests and MaterialRuntimeTests.

Reused `FSceneImportTests.PreparedOutputsKeepPreviewIdentitiesAndReportProgress`
with three outputs, five isolated runs per revision and a separate Tracy run.
Local receipts are under `Build/NewPackagePublication/`. Host CPU is the median
of system busy samples taken about every 40 ms during each test process window,
including setup. This is load context, not CPU time charged to import.

| Revision | Elapsed ms, all runs | CPU % in run order | Median elapsed / longest tick / compilation tick sum (ms) |
| --- | --- | --- | --- |
| P0 historical | See [baseline](AssetProductionBaselines.md) | Unrecorded | 110.86 / 17.24 / 15.29 |
| P2 control | 168.66, 102.08, 40.19, 57.96, 42.43 | 100, 98.8, 48.2, 39.1, 25 | 57.96 / 12.42 / 11.84 |
| P3 | 45.13, 43.81, 46.69, 45.09, 47.26 | 16.7, 34.5, 25, 27.1, 28.1 | 45.13 / 10.30 / 9.39 |

At 25% busy, P2 took 42.43 ms and P3 took 46.69 ms. Two near-saturated
P2 runs and the missing P0 load data preclude attributing the median change
to registration. P0 also predates save and preview changes.

The P0 trace recorded 2.959 ms in `Scene.Import.Publish` and three
`ObjectGraph.Scan` calls totaling 2.246 ms across preparation, commit and
retirement. P3 recorded 0.651 ms in publication including 0.013 ms in
`Package.PublishNew` and **zero** replacement zones across the entire trace.
Retirement could run outside publication in P0. These single traces establish
the removed work, not a throughput estimate for Bistro.

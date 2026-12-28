# Dependency-Driven Asset Production Plan

Summary: Publish dependency-ready scene outputs, retain partial successes and retry failed saves.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P4 of [Asset Production and Persistence](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md)
is complete through Stage 3 on Win64 Release DurinEditor. Follow [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) guidance.

## Goal

Validate shared inputs before visibility. Retain published groups on failure
or cancellation. Treat later imports independently and retry failed writes
through ordinary package saving. Follow
UE 5.8 InterchangeTaskParsing.cpp (309–338) for per-asset prerequisites.
Durin's texture, material and mesh edges form a DAG. Each row is a group.

## Implementation Stages

### Stage 0: Prove safe recovery between groups

- [x] Exercise interruption between groups before removing scene barriers.
  The initial continuation experiment was retired in Stage 3.

### Stage 1: Schedule dependency-ready outputs

- [x] Reserve target identities and run bounded product work with local
  material readiness. Drain cancellation and retain visible results.
- [x] Verify independent progress, blocked consumers and save recovery.
  Replace traversal-order tests and document delivery and save semantics.

### Stage 2: Simplify scheduling and identity-based recovery

- [x] Remove package-wide edit tracking and registry reservations.
- [x] Queue product work through Engine, isolate material admission and verify
  cancellation and independent progress. Stage 3 removes the remaining
  identity-based continuation.

### Stage 3: Remove scene import continuations

- [x] Remove resume state and UI actions. Treat every import as a fresh submission.
- [x] Verify partial results, dependency isolation, occupied paths and ordinary save retry.

## Evidence

- Stage 3 passed the full editor build and seven targets (local report
  `batch-cb020e7f1262.xml`): SceneImportTests, EditorOperationTests,
  EditorAssetWorkflowTests, MaterialCookTests, TextureTests, StaticMeshTests
  and TextureImportWorkflowTests. SceneImportVulkanTests compiled only.
- Stage 3 removes the continuation from DurinEd, the scene adapter and both
  dialogs. Published objects and package paths remain available on failure.
  The independent mesh test also checks that a late collision preserves the
  foreign file and returns the successful branch through the import result.
- `PendingProductWaitsItsTurnAndCanBeWithdrawn` covers shared queue ordering
  and cancellation. The stalled delivery fixture includes more materials than
  the compile window. A changed preview root stops publication, while a missing
  or changed external texture blocks its consumers.
- `IndependentMeshPublishesWhileMaterialDeliveryIsStalled` passed in the suite
  and in isolation. The editor advanced without shader result delivery. The
  mapped branch published first. A later collision blocked only the dependent mesh.
- Cancellation tests cover release of unused claims and preservation of a
  published output. A fresh import rejects the occupied destination.
  `AsyncSessionReportsImportAndSaveResultsSeparately` retries a failed write
  from the live package. As in UE 5.8 AssetTools.cpp (3859–3869), normal
  save collects current dirty packages without an import-specific edit veto.
- Stage 2 checked the package layout change with a full editor build. All 14 selected
  targets passed (local report `batch-e50b58968e4f.xml`): CoreObjectReplacementTests,
  CoreObjectTests, AssetMetadataQueryTests, AssetPackageTests, AssetPackageReloadTests,
  SceneImportTests, EditorOperationTests, EditorObjectTests, EditorAssetWorkflowTests,
  TextureTests, TextureImportWorkflowTests, MaterialRuntimeTests,
  AssetCompilingManagerTests and StaticMeshTests.
- See [partial results](../../../Editor/Architecture/Assets/AssetImportFramework.md#scene-import)
  and [scheduling](../../../Editor/Architecture/Assets/AsyncAssetOperations.md).
  Shared preflight and one large game-thread operation can still exceed a frame.
  No large-scene throughput claim is made.

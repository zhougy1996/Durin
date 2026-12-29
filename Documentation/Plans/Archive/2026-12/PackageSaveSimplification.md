# Package Save Simplification Plan

Summary: Separate durable package writes from editor state, diagnostics and scheduling.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

Stages 0–2 are complete in `a5d2e656d`. Engine and Sandbox were checked for consumers.
Windows MSVC with Win64-Debug-DurinEditor built `all` after the DPackage
layout change. The following targets passed (1,767 cases passed, seven
skipped due to symlink privileges or optional qualification fixtures).

- PackagePersistenceTests, AssetPackageTests, PackageWriterContractTests,
  CoreObjectTests, CoreFileSystemTests, CoreTransactionContractTests
- AssetRuntimeLifecycleTests, CookFunctionalTests, LevelMutationTests,
  TextureImportWorkflowTests, MaterialCompilerTests, MaterialRuntimeTests
- SceneImportTests, EditorOperationTests, EditorHostToolTests,
  ContentBrowserDataTests, ContentBrowserWorkflowTests, AssetPackageReloadTests

The material resave failure exposed a read lease retained past publication.
A new test reproduced the conflict before the fix and passed afterward.
The final combined run passed 17 targets. A cancellation test still inferred
loader retirement from file availability. After changing only that test
to require checked unloading, its isolated run and all 318 AssetPackageTests
passed. Other results apply unchanged. An earlier editor close veto test
assumed unordered editor traversal order and passed on rerun without edits.

Stages 3–4 are complete in this commit based on `a5d2e656d`. On Windows
MSVC, Win64-Debug-DurinEditor built `all` and passed the same 18 targets
together (1,771 cases passed, seven skipped for the reasons above). The
editor veto test again failed once and passed unchanged in the combined run.
Coverage includes cancellation, bounded batch progress, retry behind a
captured revision, authored and Cook round trips with PreSave additions,
and rejection of late graph changes or loss of Cook eligibility.

## Goal

Keep [saved content](../../../Runtime/ObjectSystem/PackagePersistence.md), conflict
detection, recovery and newer edits safe. Keep asset validation and catalog
publication in Engine. Allow file transactions to finish before observers run.
Preserve the single-save capture point and GameThread serialization.

## Implementation Stages

### Stage 0: Define observable save outcomes

- [x] Replace tests and contracts tied to transient Dirty changes, callback
  timing inside file replacement, injected writers and global resolution.
  Retain checks for content, later edits, cancellation, rollback and recovery.

### Stage 1: Clear Dirty only for a committed revision

- [x] After Stage 0 track package modifications including repeated edits and
  transaction replay. Leave pending and failed saves alone. Verify that only
  a matching authored revision clears Dirty unless KeepDirty is set.

### Stage 2: Finish file transactions before publication

- [x] After Stages 0–1 require explicit destinations and use one concrete
  Core file transaction. Keep rollback inside Core. Report cleanup trouble
  as a diagnostic and preserve recovery information.
- [x] Update package state, publish metadata and notify observers after
  releasing file access. Distinguish catalog failure from listener diagnostics.
  Migrate Engine and Sandbox consumers and verify [build](../../../Agents/BuildAndRun.md)
  and [test](../../../Agents/Testing.md) coverage of persistence and editor workflows.

### Stage 3: Consolidate pending save ownership

- [x] After Stage 2 let the scheduler retain pending requests without a
  resubmission protocol. Verify retry order, cancellation and bounded progress.

### Stage 4: Separate PreSave discovery from frozen harvest

- [x] After Stage 3 separate preparation, harvest, encoding, writing and
  completion. Allow legal PreSave graph growth and verify frozen export
  identity, Cook and authored round trips.

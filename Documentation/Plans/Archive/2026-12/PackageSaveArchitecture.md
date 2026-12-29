# Package Save Architecture Plan

Summary: Give CoreDObject one per-package save lifecycle, keep asset policy in Engine and isolate file replacement from serialization.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

All five stages are complete. CoreDObject owns capture, admission and
completion. Engine selects packages and handles policy and user decisions.
Core owns the file replacement transaction.

Stage 0 (`54ca24f07`) reproduced incorrect publication for object-only filters.
PackagePersistenceTests passed with the fix. Stages 1 and 2 were validated
together on `6c982e38f`, based on `54ca24f07`, using
Win64-Debug-DurinEditor on Windows with MSVC. All 1,058 cases passed across
PackagePersistenceTests, AssetPackageTests, PackageWriterContractTests,
CoreObjectTests, CookFunctionalTests, AssetRuntimeLifecycleTests,
LevelMutationTests, TextureImportWorkflowTests, MaterialCompilerTests
and MaterialRuntimeTests. The material instance typed-override resave failed
once with a boolean diagnostic. With detailed error reporting it passed
both alone and in the full selection. The original cause remains unknown.

Stages 3 and 4 were validated together on this commit based on `6c982e38f`
with Windows MSVC and Win64-Debug-DurinEditor. Launch built successfully.
The ten targets above plus CoreFileSystemTests, EditorOperationTests and
EditorHostToolTests passed together (1,467 passed, five symlink cases skipped
for missing privileges). The editor prompt test exposed a retry queued behind
a later cancellation. Prioritizing retries while preserving the deferred
revision passed both the isolated case and the combined run. Engine and
Sandbox consumers were checked for retired interfaces.

A local Debug probe measured one complete asset with 300 KiB external bulk
after three warmups. Across 20 samples, median / p95 in milliseconds were
1.29 / 1.61 for capture, 1.03 / 1.19 for encoding and 5.11 / 16.85 for file
staging. These isolated calls exclude scheduling, commit and cleanup.
This diagnostic does not establish a performance baseline or justify worker
encoding. Capture and encoding remain on GameThread.

## Goal

Make the same owner responsible for completing every accepted save, whether
called directly, launched asynchronously or selected by a batch. Preserve
[package persistence](../../../Runtime/ObjectSystem/PackagePersistence.md),
[serialization](../../../Runtime/ObjectSystem/Serialization.md#package-harvest-and-export-writing)
and [asset publication](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md#asynchronous-save-staging).
Keep DAST, editor entry points and Cook output compatible. Changing package
selection semantics, running live serializers on workers and replacing the
Cook deployment pipeline are separate decisions.

## Source comparison

UE 5.8.0, CL 53629095. Paths below are relative to Engine/Source.

| Responsibility | UE reference | Durin baseline |
| --- | --- | --- |
| Caller inputs | `Runtime/CoreUObject/Public/UObject/SavePackage.h:62,189` separates per-call FSavePackageArgs from reusable FSavePackageContext settings, writer and capabilities. | `Runtime/CoreDObject/Public/DObject/PackagePersistence.h:39` combines options, writer selection, capture, execution and direct write creation. Even capture-only clients construct a writer context. |
| One save | `Runtime/CoreUObject/Private/UObject/SavePackage/SaveContext.h:587` holds private FSaveContext state. FHarvestedRealm owns its linker. | `Runtime/CoreDObject/Public/DObject/PackageSaveOperation.h:11` exposes object retention, staging results and a templated launcher to Engine. |
| Execution | `Runtime/CoreUObject/Private/UObject/SavePackage2.cpp:4012,4090–4241` shares BeginSave, InnerSave and EndSave between Save and SaveAsync. Async schedules Begin and End on GameThread. Once Begin succeeds, End runs even after inner failure. | `Runtime/CoreDObject/Private/DObject/PackagePersistence.cpp:260` prepares paths, captures, encodes and builds file transactions before async submission returns. Only staging runs off-thread. |
| Harvest | `SavePackage2.cpp:3906` harvests, validates and writes selected realms in the inner phase. | `Runtime/CoreDObject/Private/DObject/PackageCapture.cpp:1499` runs PreSave, selection, defaults, HarvestPackage and WriteExports into detached tables. Cook and byte-only callers also consume these tables. |
| Output | UE Core `Public/Serialization/PackageWriter.h:108–184` accepts package and bulk data. `Editor/UnrealEd/Private/Cooker/CookSavePackage.cpp:426,520` brackets Cook output with BeginPackage and CommitPackage. | `Runtime/Core/Public/Misc/PackageWriter.h` accepts physical replacement records. Durin's writer provides rollback and recovery. The format encoder is ObjectPackage::WritePackage. |
| Batch | `SavePackage2.cpp:4242` prepares packages, parallelizes InnerSaveInternal and posts results. | `Runtime/Engine/Private/Asset/AssetPackageOperations.cpp:182` implements incremental Tick, cancellation, retry, pressure handling and headless Finish. |

UE permits object creation in some PreSave paths. Durin currently rejects
persistent graph growth. UE also schedules Begin asynchronously. Durin callers
can edit objects immediately after submission and expect the original revision
on disk. Copying UE's task placement would change that guarantee.

## Target ownership

```text
Editor / asset callers -> Engine save policy and batch
                                      |
File-only callers ----------------> CoreDObject save entry points
                                      |-- private per-save context and scheduler
                                      |-- capture -> detached linker -> DAST encoding
                                      |-- package destination and companion selection
                                      +-> Core file transaction

Cook / byte-only callers ---------> capture and encoding as needed
Launch / asset runtime -----------> CoreDObject host lifecycle
```

- Keep per-call inputs immutable. Move capture to an independent function
  accepting only capture policy and emission mode. Retire the existing
  FSavePackageContext facade after migrating callers. Introduce a reusable
  settings object only if clients actually share configuration.
- Replace public FPackageSaveOperation and its Engine subclass FAssetSave
  with one private FSaveContext. Engine supplies an owned, optional policy
  through a CoreDObject interface. Limit it to validating encoded metadata,
  rechecking the writable destination and consuming the committed revision.
  Engine constructs redirect mappings and checks residency before entry.
  No Engine types, Registry lookups or global publication hooks in CoreDObject.
- CoreDObject determines package identity, alternate extension ownership,
  companion removal and expected destination stamps. Core owns temporary
  names, exclusive creation, replacement, rollback and recovery paths.
  Keep explicit paths local to file backend tests that need fault injection.
  Keep the existing codec and physical writer separate. A second logical
  writer interface needs a real alternate output consumer.
- CoreDObject owns capacity, pending package exclusion, task lifetime and
  progress under pressure. Engine owns input order, cancellation, preparation,
  retry and reporting. Launch and AssetRuntime use named host operations for
  polling, closing admission and draining.

## Implementation Stages

### Stage 0: Resolve observable behavior at risk

- [x] Exercise an object-only filter excluding a real child through sync and
  async persistence. The original authored-save predicate missed
  ObjectFilter. Verify Dirty, disk membership and saved
  notifications. Centralize classification and fix any discrepancy with
  the filtered snapshot contract. Include PropertyFilter, overrides and Cook.
- [x] Check the two paths in Commit. The original stamp output also
  controlled verification and notification timing. Decide which readers
  need protected notification and how listener failure affects publication.
  Preserve destination protection for asset listeners, successful nested
  saves of other packages and committed results on cleanup failure.
- [x] Record the outcome for rejection, cancellation before submission, failed
  staging, conflict, failed rollback and committed cleanup error. Assert
  visible bytes, error identity, write state, recovery paths, Dirty, event
  count and Registry revision where applicable. Include edits while pending.

### Stage 1: Separate capture from persistence

- [x] After Stage 0, extract capture and migrate Engine's AssetPackageLinkerCapture,
  byte serialization, Cook preparation and direct test consumers. Keep
  PreSave once per logical capture and preserve Cook's transformations
  between capture and encoding.
- [x] Share encoded main bytes, companion bytes and canonical metadata where
  both ordinary and byte-only saves need them. Avoid computing unused output.
  Verify deterministic bytes, references, overrides, tags and bulk placement.
  Capture-only calls must require no writer, destination or scheduler.

### Stage 2: Unify per-package execution and asset publication

- [x] Following Stage 1, route file and asset saves through BeginSave,
  InnerSave and EndSave. Begin validates and captures the revision on
  GameThread. Keep encoding synchronous initially so metadata rejection and
  exact byte admission retain their timing. Inner performs detached staging.
  End revalidates, commits or recovers, reconciles package state and publishes
  on GameThread. Complete exactly once after successful Begin, including
  inner failure. Release abandoned deferred snapshots without publishing.
- [x] Replace the optional stamp output as a control flag with explicit
  verification policy and an internal committed revision carrying metadata
  and verified stamp when required. Preserve FSavePackageResult as the public
  report. Publish only verified commits, including committed cleanup errors.
  Keep caller KeepDirty separate from per-operation dirty restoration.
- [x] Remove derived Complete dispatch, protected state access and the
  synchronous-only mutation coordinator forwarding path if it still adds
  no policy. Verify sync, async, dropped handles and shutdown through Engine.

### Stage 3: Hide scheduling and simplify batch execution

- [x] After Stage 2, replace disk-or-blocker out parameters and invalid tasks
  with explicit internal submission outcomes for accepted, deferred and
  rejected work. Single callers still receive a valid task. Retain a captured
  revision across temporary pressure without rerunning PreSave.
- [x] Move wait selection and progress into CoreDObject. Ensure a blocking
  batch can finish on GameThread without pumping unrelated work. Exercise
  pending duplicates, slot and byte pressure, cancellation, retry, later edits
  and shutdown. Test capacity policy locally with bounded inputs.
- [x] Migrate EngineLoop and AssetRuntime host calls. Remove public
  PackageSavePrivate scheduling access from batch and host callers.

### Stage 4: Move physical staging into Core and verify consumers

- [x] After Stage 2, let the file backend allocate its own staging and backup
  names. Use explicit write and removal intents so a zero-byte file is
  unambiguous. Keep checking destination stamps captured before object
  serialization. Verify main and companion conflicts, alternate extensions,
  competing readers, rollback and retained recovery paths.
- [x] After Stages 1–4, audit production and test consumers in Engine and
  Sandbox. Update the owning contracts and record the validated revision,
  preset, selections and results using the [build](../../../Agents/BuildAndRun.md)
  and [test](../../../Agents/Testing.md) workflows. Cover persistence, writer,
  asset package, lifecycle, Cook and affected editor consumers. Build Launch
  when its host calls change. Reuse passing evidence for unchanged inputs.
- [x] Profile capture, encoding and disk transfer separately before proposing
  worker encoding. Require evidence of detached input lifetime, thread-safe
  codec dependencies, bounded memory and unchanged submission semantics for
  any later scheduling change.

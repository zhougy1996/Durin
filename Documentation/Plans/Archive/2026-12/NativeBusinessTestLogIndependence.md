# Native Business Test Log Independence Plan

Summary: Remove log-dependent assertions, redundant cases and capture helpers from asset and rendering tests while preserving observable behavior.

Last reviewed: 2026-12-21

Status: Archived
Completed: 2026-12-21

## Current Status

Completed all three stages. The six targets below passed together on
Win64 Debug at `a456ba02e` (33.41 s test time). The Stage 0 audit in
`16ff67f02` found no external selectors for the removed or renamed cases.

- Merged `CacheWarningsDoNotFailBuild` into
  `EngineProviderPathPreservesKeysAndRecoversCorruption`. The service
  diagnostics test alone did not cover a direct mesh build. The provider
  test now checks for a non-null product with the cache root blocked by a file.
- Merged `PendingAuthoredCubeDoesNotReportMissingPlatformData` into
  `SelectsDeterministicallyAndRetiresExactSnapshots`. Its active world now
  checks the cube before assignment and after rendering commands drain.
- Renamed the material and texture cases to
  `MissingEngineContentLeavesDefaultMaterialUnset` and
  `DdcStoreFailureKeepsCompleteProductAndCompletesOnce`. Deleted
  `AssetCacheLogTestSupport.h`, its optional builder hook and local sessions.
  Incidental wording, silence and warning counts intentionally lost coverage.
- A repeat scan of Engine, Sandbox and RoadWeaver tests found no capture
  helper references. Direct `FLogger::Get` or `ReadRecords` uses remain in
  `LoggerTests.cpp` (logger behavior), `PackageTests.cpp` (warning policy)
  and `NativeQualificationSupport.h` (qualification session).
- With Stages 1 and 2 applied together on `16ff67f02`, all six targets and
  `StaticMeshBuildQualificationTests` passed (7/7). After simplifying failure
  messages in the serialization case, `StaticMeshTests` passed again.
  Both merged cases and the renamed texture store failure case also passed
  individually. Logger initialization and retained heap growth were outside
  this validation.

## Goal

Ordinary tests should pass or fail on returned values, typed errors, state
transitions, produced data and completion behavior. Changing a log category,
wording, verbosity or count should leave those results unchanged. Preserve
owned diagnostics returned by APIs and failure context printed by GoogleTest.

Keep [NativeTestSupport](../../../../Engine/Tests/NativeTestSupport/Private/NativeTestSupport.cpp),
[Core logging](../../../Runtime/Core/Logging.md), production code, build rules and
qualification settings unchanged. Do not add a shared cursor, sink, mock
logger, test mode or replacement capture helper. Keep normal diagnostic
output available. This work makes no promise about reducing retained log
memory or changing process startup.

## Scope and deletion decisions

| Owner | Remove | Preserve |
| --- | --- | --- |
| [StaticMeshTests](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshDerivedDataCacheTests.cpp) | Unread `LogSession` objects in working-set rejection, material validation and position expansion. Remove capture/reset calls, silence checks and the collision warning count bound elsewhere. | Prior output on failure, cache keys, recovery from corruption, bulk reads, compilation state, serialization and installable collision. |
| [TextureTests](../../../../Engine/Tests/Native/EngineTests/Private/Texture/TextureBuildTests.cpp) | Compressor silence checks in cube, volume and 2D recipes, volume DDC silence checks and both exact log counts on store failure. | Owned recipe errors, invalid inputs, mip values, key sensitivity, valid products despite a blocked cache, publication and completion count. |
| [MaterialRuntimeTests](../../../../Engine/Tests/Native/EngineTests/Private/Materials/MaterialRenderRepresentationTests.cpp) | Category, severity and message matching in `MissingEngineContentReportsUnavailableDefaultMaterial`. | Initialization fails and no default material is published. |
| [AssetCookTests](../../../../Engine/Tests/Native/AssetTests/Private/CookedAssetTests.cpp) | The local logger session, cursors and warning-prefix count in `ExpectCookedTextureDecodeBoundaries`. | Preserve installed data, reject malformed and trailing bytes, unlock bulk data and allow retry for all three texture families. |
| [SkyBoxTests](../../../../Engine/Tests/Native/EngineTests/Private/SkyBox/SkyBoxComponentTests.cpp) | The private log session and negative message match in `PendingAuthoredCubeDoesNotReportMissingPlatformData`. | Setting a pending authored cube and draining render commands leaves platform data unbuilt. Keep rendering synchronization distinct from logger flushing. |
| [AssetPackageTests](../../../../Engine/Tests/Native/AssetTests/Private/PackageTests.cpp) | No blanket deletion of `ObjectLoadsWarnByDefaultAndHonorWarningFlags`. | The [asset loading contract](../../../Runtime/Assets/Packages/AssetPackages.md) specifies one default warning and suppression by `NoWarn` or `Quiet`. Keep this narrow output test isolated. Validate type mismatch through the returned error. |

Logger, console history, crash reporting and death tests with explicit
output contracts stay outside this cleanup. UE 5.8's
`Core/Private/Misc/AutomationTest.cpp` handles expected messages separately
in the automation framework. Durin can keep the few explicit output
contracts local without adopting that machinery.

## Implementation Stages

### Stage 0: Establish coverage and deletion boundaries

- [x] Search Engine, Sandbox and RoadWeaver test sources for `FCacheLogCapture`,
  its includes and parameters, direct logger lifecycle calls, history reads
  and output assertions. Classify each use as business behavior, explicit
  diagnostic policy or test infrastructure. Check filters and references
  to cases proposed for removal.
- [x] For each deletion candidate below, identify a surviving test exercising
  the same input, execution path and observable outcome. Record uncovered
  behavior and the baseline results of the affected targets here. Resolve
  any newly discovered explicit output contract before deleting coverage.

### Stage 1: Remove log assertions and merge redundant cases

- [x] Apply the scope table. Delete unused session objects and local logger
  setup, teardown, log directories, flushes and cursor reads with their last
  consumers. Keep all functional assertions. Rename cases that still promise
  log reporting after the change and update any affected selectors.
- [x] Compare `CacheWarningsDoNotFailBuild` with
  `DiagnosticsExposeColdWarmAndPersistenceFailureWithoutPollingIo`. Preserve
  the direct builder's valid product under a blocked DDC path. Delete the
  standalone case if covered. Remove the check of the untouched local error
  string either way.
- [x] Fold the pending cube check into an existing equivalent component test
  if possible. Retain a focused behavior case when the alternative tests
  only rendering or binding. Do not require a GPU to replace CPU coverage.
- [x] Remove capture arguments from callers and the optional parameter and
  reset in [BuildRenderForTest](../../../../Engine/Tests/Native/EngineTests/Private/StaticMesh/StaticMeshBuildTestSupport.h)
  together. Run the affected targets. Record the surviving coverage for
  every removed case. Leave no dummy capture to satisfy a signature.

### Stage 2: Delete capture infrastructure and close the audit

- [x] Delete `AssetCacheLogTestSupport.h`, including `FCacheLogCapture`,
  `ActiveCaptures`, history filtering and reference-counted shutdown.
  Remove stale includes and dependencies. Combine this deletion with
  Stage 1 when the last use disappears in that change.
- [x] Repeat the source audit. Verify that the five migrated files have no
  log-dependent verdicts or logger lifecycle code. Record any remaining
  direct consumers and their contract. Leave `FQualificationLogSession` and
  process-wide initialization decisions for separate work.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Validate the five migrated targets
  and the package warning-policy case on the final relevant inputs. Compare
  representative formerly log-dependent cases alone and in their normal
  target process. Reuse valid results. Record revision, removed cases,
  helper deletions, test results and outstanding limitations before closure.

# Asset Production and Persistence Roadmap

Summary: Produce dependency-ready assets, publish new packages without global replacement, and share bounded saving across editor and import workflows.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

[P0 Asset Production Baselines](../../../Plans/Archive/2026-12/AssetProductionBaselines.md) is complete.
[P1 Bounded Package Saving](../../../Plans/Archive/2026-12/BoundedPackageSaving.md) includes the Stage 1 simplification.
The three scheduled runs missed P0 first-write throughput during variable
host load. The [five-run comparison](../../../Plans/Archive/2026-12/BoundedPackageSaving.md#stage-1-measurements)
retains the slow samples. [P2 Editor Preview Scheduling](../../../Plans/Archive/2026-12/EditorPreviewScheduling.md)
is complete. [P3 New Package Publication](../../../Plans/Archive/2026-12/NewPackagePublication.md) is complete.
Fresh registration recorded zero global reference scans. [P4 Dependency-Driven Asset Production](../../../Plans/Archive/2026-12/DependencyDrivenAssetProduction.md)
is complete. Partial results retain published assets. Each import starts a new request.
[P5 Scene Geometry Identity](../../../Plans/Archive/2026-12/SceneGeometryIdentity.md) and
[P6 Surface Translation and Material Reuse](../../../Plans/Archive/2026-12/SurfaceTranslationAndMaterialReuse.md)
are complete. [P7 Asset Workflow Qualification](../../../Plans/Archive/2026-12/AssetWorkflowQualification.md)
passed the synthetic gates. A new process reopened 49 saved packages including
cancelled and failed writes after retry. Median first-write throughput reached
129.2 packages/s at 2,000 packages. Host load varied substantially. The
measurements do not predict large-scene performance.
The [import](../../../Editor/Architecture/Assets/AssetImportFramework.md),
[editor save](../../../Editor/Architecture/Assets/AssetTools.md#saving-and-feedback)
and [package persistence](../../../Runtime/ObjectSystem/PackagePersistence.md)
contracts describe the shared save pipeline.

At `7caf77944`, the local Bistro Exterior inventory contained 1,591 mesh,
132 material and 132 texture packages. All saved textures were base colors.
The FBX had 1,296 geometries, 1,591 material assignments across their models
and 405 texture connections, including 132 normals, 131 specular maps and
10 emissive maps. The counts suggest a split at material boundaries. Verify
source identity on small fixtures before choosing a parser or regrouping meshes.
These observations establish coverage gaps only. P0 measured synthetic
workloads independently of Bistro.

## Outcome

One import session can report a coherent result without holding every product
private until the slowest material finishes. A user can save a large selection,
keep editing, cancel pending work and retry failed writes from live packages.
An asset becomes visible only when its required references are usable. A
successful import, a committed file and a completed level placement are
separate facts.

Use UE 5.8 as a design reference. Interchange's `InterchangeTaskParsing.cpp`
orders factory tasks by dependencies and separates game-thread creation,
asynchronous work and finalization. `InterchangeTaskCompletion.cpp` retains
session completion and registry notifications. UnrealEd's `FileHelpers.cpp`
still has per-package save loops. CoreUObject distinguishes asynchronous file
writes from concurrent serialization. Adopt those distinctions and measure
Durin's costs before adding concurrency.

## Ownership and boundaries

| Owner | Responsibility | Remove from the current path |
| --- | --- | --- |
| CoreDObject | Capture live state, own package file transactions and expose safe registration of new packages. Keep replacement and reference migration for existing identities. | Global pinning and reference scans solely to register fresh identities. |
| Engine | Coordinate asset save admission, lifetimes, dependencies, budgets and per-package outcomes over the existing persistence operations. | Independent serial batch semantics in each caller. |
| AssetRegistry | Apply committed metadata in batches and invalidate affected views. | One catalog broadcast per package as an assumed requirement. |
| DurinEd and editor clients | Own prompts, progress, thumbnail policy, undo and placement. | Local writer loops and mandatory synchronous rendering of every missing preview. |
| AssetTools and AssetForgeBuiltins | AssetTools owns session lifetime and reporting. Builtins translate source data, plan products and supply family builders and dependency edges. | Scene-specific save scheduling, global replacement budgets and format rules in generic execution. |

Keep runtime layers independent of editor tasks. Reuse the existing task
scheduler, package writer, asset compilation services and material recipes.
Introduce a shared abstraction only when its owner can retire an existing
responsibility. A synchronous caller can wait on the same operation.

## Milestones

Each title names a proposed child plan. Start with the save path. Publication
and translation can proceed independently after their stated prerequisites.

- [x] P0: **Asset Production Baselines**. No prerequisite. Establish reproducible
  small fixtures, phase counters and a contract inventory. Exit when measurements
  distinguish object preparation, compilation, publication, thumbnails, capture,
  encoding, staging, commit and catalog work, and each proposed contract removal
  names its consumers and replacement observable.
- [x] P1: **Bounded Package Saving**. Requires P0. Unify Editor Save All,
  Content Browser, Engine batch saves and import persistence. Exit when independent
  writes can overlap within operation and byte budgets, oversized work has an
  explicit outcome, and all callers agree on cancellation, retry, dirty state
  and per-package results under injected failures. Retire redundant loops.
- [x] P2: **Editor Preview Scheduling**. Requires P1. Separate generated preview
  readiness from durable asset data. Exit when cold bulk saves can finish without
  waiting for individual GPU readbacks, custom thumbnails survive reload, and
  missing or stale previews regenerate without dirtying authored content.
- [x] P3: **New Package Publication**. Requires P0. Separate fresh registration
  from replacement. Exit when disjoint creations avoid whole-object scans,
  competing destinations cannot overwrite each other, and failed admission
  leaves no leaked identities or private references. Verify reload and real
  replacement independently. Keep session-wide acceptance until P4.
- [x] P4: **Dependency-Driven Asset Production**. Requires P1 and P3. Replace
  scene-wide build and compile barriers with dependency-ready work under memory
  and game-thread budgets. Exit when an unrelated branch can complete during
  a stalled compile, failed dependencies block their consumers, and partial
  results expose published objects even after failure or cancellation.
- [x] P5: **Scene Geometry Identity**. Requires P0. Preserve geometry, sections,
  instances, transforms and authored material slots through translation. Exit
  when a shared multi-material mesh round-trips as one resource with multiple
  sections, while distinct geometries under one node remain distinct. Preserve
  explicit combined import and world-space pivot compensation.
- [x] P6: **Surface Translation and Material Reuse**. Requires P0 and a stable
  source binding identity from P5. Exit when FBX and glTF fixtures retain
  supported surface inputs through preview, build and source-free reload,
  diagnose losses by input and reuse compatible material parents. Keep texture
  decoding in [Texture Format and DDS Import](../../../Plans/Archive/2026-12/TextureFormatAndDDSImport.md)
  and shader behavior in the [Material System roadmap](../../MaterialSystem.md).
- [x] P7: **Asset Workflow Qualification**. Requires P2, P4, P5 and P6.
  Compare against P0 on the same workloads and exercise import, save, reopen,
  cancellation and save retry together. Exit when the correctness gates hold,
  measured results meet the budgets selected from P0, superseded paths are
  gone and the owning reference documents describe the shipped behavior.

## Publication and partial results

Separate destination ownership, live visibility, disk commit and session
completion. Validate shared inputs and coordinate new paths across active
imports before exposing the first group. Check actual occupancy again at
publication. Revalidate mapped assets when consumed.
An overlapping import must never silently adopt another session's products.

Publish the smallest group that must become visible together, including hard
reference cycles. Dependencies outside the group must already be usable.
Keep required material readiness local to its consumers. Release intermediate
products as their last consumer finishes. A scheduling batch may contain many
independent groups and carries no additional atomicity promise.

Before publication, cancellation discards private candidates. Afterwards,
stop admitting work, drain admitted operations and report each visible, failed,
blocked or skipped output. Keep successful independent groups. Place actors
only for an accepted placement set in one editor undo operation. Undo must
leave independently published assets intact.

**Partial results are final.** Keep published objects and report their paths
even if production fails or stops. The user can save those packages normally.
A subsequent import checks all requested destinations as a new submission.
A previous result grants no right to adopt or overwrite an occupied path.
Retry failed writes from the current live packages through ordinary saving.

## Contracts and tests to retire

Change the contract, callers and tests together in the owning plan. Delete
obsolete assertions and fixtures once their useful guarantees have an owner.
Avoid compatibility switches that reproduce old scheduling for tests.

| Existing evidence | Decision and replacement coverage |
| --- | --- |
| Scene progress | P4 checks preview identity and monotonic counts in `PreparedOutputsKeepPreviewIdentitiesAndReportProgress`. `IndependentMeshPublishesWhileMaterialDeliveryIsStalled` checks local readiness and blocked consumers. |
| Fresh publication and cancellation | P3 folded the large-output check into `BatchCancellationDrainsSubmittedSavesAndPreservesUnsubmittedPackages`. P4 tests cancellation before and after registration. A separate test holds an actual unrelated replacement open. |
| `CompetingImportsHaveOneDestinationOwner` | Either import may win. P4 claims all new paths before exposing any output and diagnoses conflicting paths. |
| `BatchCancellationFinishesSubmittedPackageAndSkipsRemainingPackages` | Remove the exact one-saved-package assertion. Control admission in the fixture, cancel with multiple writes in flight and reconcile each outcome with files, registry and dirty state. |
| `SequentialPackageSavesPublishEarlierPackagesBeforeLaterFailure`, `BatchSaveFreezesInputOrderAcrossSaveCallbacks` | Preserve frozen membership, stable result ordering and truthful commits. Drop execution-order and saved-prefix assumptions. Exercise a failure between two independent successes and a blocked dependent. |
| `EditorSaveGeneratesMissingAndDirtyPackageThumbnails`, `MaterialSavePublishesStudioLightingWithoutAdvancingTheEditorFrame` | Retired in P2. Pool tests cover rendering and cache invalidation. Save tests check stalled renderers and preservation of custom images. |
| `InstanceParentsReportPartialMappingsAndRejectEmptyMatches` | Keep explicit parent selection. Report missing active inputs and reject empty mappings before publication. |

The relevant suites are [scene import](../../../../Engine/Tests/Native/EngineTests/Private/Texture/SceneImportTests.cpp),
[package assets](../../../../Engine/Tests/Native/AssetTests/Private/PackageTests.cpp)
and [thumbnail rendering](../../../../Engine/Tests/Native/EngineTests/Private/ThumbnailVulkanTests.cpp).
Keep tests for replacement cycles, stale destinations, source-free reload,
shutdown draining and user edits. Share fixtures across front ends. Exercise
writer failures at the writer boundary and retain only caller-specific policy
tests above it.

## Save correctness and measurement

The current async path clears dirty state on admission, suppresses the later
clear and restores dirty state on unsuccessful writes. Preserve edits made
after capture, keep-dirty requests and retry after failure. A new revision
system needs evidence that these guarantees cannot otherwise hold.

Keep live-object access and PreSave on the owning thread. Only detached data
may cross into worker encoding. Throttle capture as well as file writes.
Serialize conflicting destinations. Preserve main and bulk file recovery,
including committed writes with cleanup errors. A consumer must not be
reported durably complete with missing required dependencies. Keep catalog
visibility consistent with save completion even when notifications coalesce.

Use synthetic selections of 10, 100, 500 and 2,000 small packages plus mixed
payload sizes, shared dependencies and a deliberately slow branch. Compare
first save and resave with cold, cached and disabled generated previews.
Record throughput, longest game-thread stall, peak detached bytes, queue
depth, object scans, registry broadcasts and failure outcomes. Set regression
limits before optimization. Keep raw samples under ignored build output and
record reproducible summaries in child plans. Follow the repository
[build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

## Conditional work

- P5 selected ufbx after Assimp exposed three meshes for the two source
  geometries in `SharedGeometry.fbx`. Keep mesh identity independent of
  display names, material partitions and node membership.
- P6 keeps mesh defaults shared. Split placement applies per-node differences
  to components. Combined import resolves the same slot table during expansion.
- P6 samples base alpha directly, including supported DDS sources. Independent
  metallic and roughness textures use red. Scaled normal and occlusion maps
  still require derived pixels and remain unsupported for DDS.
  Named UV sets with inconsistent channel indices currently warn and use UV0.
- Move encoding off-thread only if capture and encoding measurements justify
  a detached representation. Prove byte equivalence and bounded memory first.
- Keep general reimport, incremental import and source relocation separate from P4.
- Run Bistro only after synthetic qualification and explicit selection. Its
  5.2 preset uses Specular G for roughness and B for metallic, leaves AO at
  one, and preserves BaseColor alpha and DirectX normals. Exercise this
  as an explicit preset alongside ordinary FBX specular inputs. Do not infer
  channel packing from filenames. Local Bistro files are never a CI dependency.

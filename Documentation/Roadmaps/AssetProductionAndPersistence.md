# Asset Production and Persistence Roadmap

Summary: Produce dependency-ready assets, publish new packages without global replacement, and share bounded saving across editor and import workflows.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

[P0 Asset Production Baselines](../Plans/AssetProductionBaselines.md) is complete.
[P1 Bounded Package Saving](../Plans/BoundedPackageSaving.md) includes the Stage 1 simplification.
The three scheduled runs missed P0 first-write throughput during variable
host load. The [five-run comparison](../Plans/BoundedPackageSaving.md#stage-1-measurements)
retains the slow samples. [P2 Editor Preview Scheduling](../Plans/EditorPreviewScheduling.md)
is complete. P3 can address fresh publication.
The [import](../Editor/Architecture/Assets/AssetImportFramework.md),
[editor save](../Editor/Architecture/Assets/AssetTools.md#saving-and-feedback)
and [package persistence](../Runtime/ObjectSystem/PackagePersistence.md)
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
keep editing, cancel pending work and retry failures without reimporting assets.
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
- [ ] P3: **New Package Publication**. Requires P0. Separate fresh registration
  from replacement. Exit when disjoint creations avoid whole-object scans,
  competing destinations cannot overwrite each other, and failed admission
  leaves no leaked identities or private references. Verify reload and real
  replacement independently. Keep session-wide acceptance until P4.
- [ ] P4: **Dependency-Driven Asset Production**. Requires P1 and P3. Replace
  scene-wide build and compile barriers with dependency-ready work under memory
  and game-thread budgets. Exit when an unrelated branch can complete during
  a stalled compile, failed dependencies block their consumers, and interrupted
  sessions can safely resume or report conflicts under the recovery rules below.
- [ ] P5: **Scene Geometry Identity**. Requires P0. Preserve geometry, sections,
  instances, transforms and authored material slots through translation. Exit
  when a shared multi-material mesh round-trips as one resource with multiple
  sections, while distinct geometries under one node remain distinct. Preserve
  explicit combined import and world-space pivot compensation.
- [ ] P6: **Surface Translation and Material Reuse**. Requires P0 and a stable
  source binding identity from P5. Exit when FBX and glTF fixtures retain
  supported surface inputs through preview, build and source-free reload,
  diagnose losses by input and reuse compatible material parents. Keep texture
  decoding in [Texture Format and DDS Import](../Plans/TextureFormatAndDDSImport.md)
  and shader behavior in the [Material System roadmap](MaterialSystem.md).
- [ ] P7: **Asset Workflow Qualification**. Requires P2, P4, P5 and P6.
  Compare against P0 on the same workloads and exercise import, save, reopen,
  cancellation and recovery together. Exit when the correctness gates hold,
  measured results meet the budgets selected from P0, superseded paths are
  gone and the owning reference documents describe the shipped behavior.

## Publication and recovery rules

Separate destination ownership, live visibility, disk commit and session
completion. Validate shared inputs and reserve conflicting output identities
before exposing the first group. Reservations protect names without pinning
the object universe. Revalidate mapped assets and destinations when consumed.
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

**P4 entry gate for partial publication.** First demonstrate recovery after
failure between two groups. Retain enough session identity to distinguish
owned successes, changed inputs, user edits and foreign occupants. Retry
missing work only when identity and dependencies still match. Otherwise
report the conflict and preserve edits. After restart, fail closed if ownership
cannot be proved. A failed save retries from the live package while available.
No automatic overwrite, destructive cleanup or general reimport is implied.

## Contracts and tests to retire

Change the contract, callers and tests together in the owning plan. Delete
obsolete assertions and fixtures once their useful guarantees have an owner.
Avoid compatibility switches that reproduce old scheduling for tests.

| Existing evidence | Decision and replacement coverage |
| --- | --- |
| `PreparationVisitsEachOutputOnceInPublicationOrder` | Remove one-output-per-tick and traversal order assertions. Check stable preview identities, monotonic progress, dependency readiness and exactly one terminal outcome per output. |
| `ScenePublishesMoreThanDefaultReplacementPackageBudget`, `WaitingImportCanCancelOrResumeAfterPeerRetires` | Keep large-output coverage. Drop the replacement threshold and artificial global retirement wait from fresh creation. Test bounded work, disjoint progress and cancellation under real contention. |
| `ConcurrentImportsOfTheSameOutputsCommitOneWholeGraph` | Retain exclusive destination ownership and collision diagnostics. Remove the prescribed winner and the requirement to commit unrelated assets in one graph. Preserve zero publication for invalid shared input. |
| `BatchCancellationFinishesSubmittedPackageAndSkipsRemainingPackages` | Remove the exact one-saved-package assertion. Control admission in the fixture, cancel with multiple writes in flight and reconcile each outcome with files, registry and dirty state. |
| `SequentialPackageSavesPublishEarlierPackagesBeforeLaterFailure`, `BatchSaveFreezesInputOrderAcrossSaveCallbacks` | Preserve frozen membership, stable result ordering and truthful commits. Drop execution-order and saved-prefix assumptions. Exercise a failure between two independent successes and a blocked dependent. |
| `EditorSaveGeneratesMissingAndDirtyPackageThumbnails`, `MaterialSavePublishesStudioLightingWithoutAdvancingTheEditorFrame` | Retired in P2. Pool tests cover rendering and cache invalidation. Save tests check stalled renderers and preservation of custom images. |
| `InstanceParentsAcceptPartialAndEmptyParameterMatches` | Preserve explicit parent selection. Report unmapped inputs. An empty match cannot count as successful automatic material translation. |

The relevant suites are [scene import](../../Engine/Tests/Native/EngineTests/Private/Texture/SceneImportTests.cpp),
[package assets](../../Engine/Tests/Native/AssetTests/Private/PackageTests.cpp)
and [thumbnail rendering](../../Engine/Tests/Native/EngineTests/Private/ThumbnailVulkanTests.cpp).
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
[build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows.

## Conditional work

- Evaluate a dedicated FBX translator only if source-level fixtures demonstrate
  lost identity or bindings in Assimp. Compare the same fixtures before adopting
  another parser. Never merge meshes solely by node or display name.
- Move encoding off-thread only if capture and encoding measurements justify
  a detached representation. Prove byte equivalence and bounded memory first.
- Add durable import manifests only if cross-session recovery is selected.
  Keep general reimport and source relocation separate from P4.
- Run Bistro only after synthetic qualification and explicit selection. Its
  source convention maps Specular RGB to occlusion, roughness and metallic,
  BaseColor alpha to opacity and normals to DirectX orientation. Exercise this
  as an explicit preset alongside ordinary FBX specular inputs. Do not infer
  channel packing from filenames. Local Bistro files are never a CI dependency.

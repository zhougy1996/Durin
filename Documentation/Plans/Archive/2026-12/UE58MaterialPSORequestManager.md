# UE 5.8 Material PSO Request Manager Plan

Summary: Give Engine one material PSO manager, release material registrations on the game thread and separate component completion from cached ownership.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Completed against Durin `43ea5dc0d` plus the changes in this commit. The
reference was local UE 5.8.2 CL 56702186. This supersedes the pending
material lifetime and per-manager links in the
[ownership migration](UE58MaterialPSOPrecacheOwnership.md). See the
[material request contract](../../../Runtime/Rendering/Pipeline/LoadPreparation.md#material-requests)
and [test fixture guidance](../../../Development/Build/NativeTestAuthoring.md).

Engine and Sandbox searches found one production owner in Renderer. Engine
now owns the service. Renderer opens it and closes it on RT before device
release. Standalone tests use an explicit open/close scope. Renderer fixtures
share the running service.

GT owns registered resources through the asset's configuration array. Only
the manager lock touches registered IDs during use, including RT clear. GT
removes entries before relinquishing the asset reference. Value keys use the
stable resource address until then. Manager-local IDs increase across clears.
Live entries index directly by ID. A slot in each entry permits constant-time
removal from its material's ID array. Collection rechecks the original ID.
Components retain independent results. GT config publication precedes
selective RT cleanup. The manager can take the RHI cache lock during release.
The accessor reads the current RHI, release decrements and queues cleanup,
and BeginFrame drops resources outside its lock. Release never calls back
into Engine. Notifications run after unlocking.

Verification used Windows x64 Debug with the final runtime sources.

- Fifteen Editor targets passed together.
  `RendererSceneContractTests`, `MeshPSOPrecacheVulkanTests`,
  `StaticMeshRenderPreparationVulkanTests`, `RendererResourceReloadVulkanTests`,
  `WorldTests`, `WaterSurfaceRenderingVulkanTests`,
  `ThumbnailVulkanTests`, `MaterialRuntimeTests`,
  `ThumbnailTests`, `MaterialThumbnailTests`,
  `TextureThumbnailTests`, `StaticMeshThumbnailTests`,
  `EditorShellTests`, `ContentBrowserWorkflowTests`,
  `StaticMeshTests`.
- After the last test-only changes, `RendererSceneContractTests` and
  `MeshPSOPrecacheVulkanTests` passed again. Other targets' inputs were
  unchanged. Coverage includes real asset GC with a retained resource and
  gated compile, same-key reentry after clear, component reset, release before
  failure notification, and Vulkan Renderer shutdown with a cached graphics
  request before pump or wait. Its retain count fell from one to zero while
  the device was still live. The native observation completed successfully.
- Game `MaterialGamePreparationTests` passed without Renderer. Build-only
  coverage included Editor `VolumetricCloudVulkanTests` and
  `MeshPSOPrecacheVulkanQualificationTests`, plus Game
  `MaterialCookGameDrawTests`. No hosted qualification or timing run.
- Reviewed the diff and removed obsolete owner and handle usages across
  Engine and Sandbox. Validation covers changed documents and the plan
  catalog including archives.

## Goal

Engine owns request identity, lookup, compilation progress and cached references.
A material registers lightweight IDs and relinquishes them on the game thread
(GT). Renderer supplies collection and configuration, pumps on the render
thread (RT) and initiates invalidation and shutdown. Components observe progress
and completion. RHI owns compile inputs, canonical PSO identity and reference
counts.

The central decision is to end material PSO ownership **before** the last
C++ reference disappears. A proxy or queued update may still need the RT
installation. Final deletion can remain deferred. Neither the deleter nor
`~FMaterial` should look up requests, release PSOs or notify components.

## UE reference and Durin decisions

Paths in this table are relative to UE `Engine/Source/Runtime/Engine`.

| Local UE 5.8.2 evidence | Decision |
| --- | --- |
| `Private/PSOPrecacheMaterial.cpp:290–321,943–958` drops the background task's material guard after submission, before native completion. | Keep the strong resource in the collecting call only. Durin's [RHI compilation jobs](../../../../Engine/Source/Runtime/RHI/Private/RHIPipelineCreation.cpp#L279) already own graphics and compute inputs. |
| `Private/Materials/MaterialShared.cpp:2595–2606,2637–2656,3339–3346` drains IDs during GT preparation and permits RT deletion. | Use Durin's explicit GT resource detachment. The final shared pointer deleter can already be running on RT, too late to begin GT preparation. |
| `Public/PSOPrecache.h:282–306` and `Private/PSOPrecacheMaterial.cpp:213–284,845–847,896` use a value key, ID lookup and one global manager. | One Engine owner and a real request ID. Avoid a separate numeric label for a shared object. Equivalent requests reuse coverage. |
| `Private/PSOPrecacheMaterial.cpp:370–464,532–577,785–839` separates active results and cached IDs, clears registrations and guards late completion. | Keep unique required waits and one release per acquired reference, including repeated IDs. Use Durin's RT pump and component notification mechanism where UE uses graph events. |

Keep [RHI retention](../../../Runtime/Rendering/Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding),
required-first admission, optional and standalone Uncached submission, shared
compilation, boosts, failure diagnostics and proxy readiness. No device
generation, runtime device recreation, per-component cancellation, new observer
service or public owning batch. Leave driver residency and default modes alone.

## Obstacles and decisions to verify

| Evidence and impact | Resolution and stop condition |
| --- | --- |
| [Material destruction](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialInterface.cpp#L686) queues proxy release. [DeferredDelete](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialProgramPreparation.cpp#L346) can run on either thread. A GT-only destructor would conflict with surviving RT users. | Move PSO teardown to the owning GT transition. Trace every resource removal, including detached or test resources. If any admitted resource lacks a GT owner, fix its admission or add an explicit GT detach at that owner before removing the destructor fallback. Do not force a render flush or add a last-reference callback. |
| [RendererModule](../../../../Engine/Source/Runtime/Renderer/Private/RendererModule.cpp#L62) publishes config on GT and retires old requests later on RT. RT cannot freely mutate a GT registration array. | Establish one synchronization rule for registration, selective removal and full clear. Prefer GT removal before RT cleanup with a non-owning registration index or synchronized ID lists if invalidation originates on RT. Prove material lifetime during any reverse access. Never dereference an unpinned key from RT. |
| [Engine shutdown](../../../../Engine/Source/Runtime/Engine/Private/Engine/EngineModule.cpp#L35) and Renderer close run at different boundaries. Tests construct several managers. | Engine owns storage. Renderer explicitly stops admission and drains it before RHI teardown. Verify headless startup, fixture cleanup and late GT detach. Reject dependence on static destruction order or a manager per fixture in production. |
| UE can clear its ID array and checks a lifecycle ID for async work. Durin allows collection reentry, selective clear and surviving component results. | Prefer manager-local non-reused numeric IDs with direct lookup and bounded live storage. Use a dense UE-style index only with proof that clear and reuse cannot alias outstanding registrations or callbacks. Check original entry identity after collecting. No global CAS allocator or device epoch. |
| [RHI release](../../../../Engine/Source/Runtime/RHI/Private/PipelineStateCache.cpp#L300) takes the cache lock and queues cleanup. Components may synchronously reenter the manager. | Audit lock order through the global cache accessor, shutdown and cleanup. Release under the manager lock only if no inverse lock or callback exists. Otherwise move only owed IDs out and drain before notifying. Keep callbacks outside locks in either case. |

If a gate fails, record the concrete caller or lock sequence, effect and
recommended contract change before proceeding with dependent work.

## Implementation Stages

### Stage 0: Establish lifecycle and thread boundaries

- [x] Search every workspace project's source and test roots for manager
  construction, request IDs, status consumers, collection, resource removal,
  config and reload paths. Trace Editor, Game and Renderer-free startup and
  shutdown. Identify which tests rely on private manager instances.
- [x] Trace accepted resource creation through GT editing, reparenting,
  cancellation, asset detach, proxy retention and final deletion. Verify
  whether any pending native task reads a material after submission.
- [x] Record the owner of each mutation, registration synchronization, ID
  reuse policy and manager-to-RHI lock order. Resolve the table's open proof
  obligations before the corresponding change.

Exit when each admitted resource has a GT release point and each retained
reference has a release path before RHI exit.

### Stage 1: A — End material ownership at game-thread detach

Depends on Stage 0.

- [x] Split persistent lookup data from the collecting parameters in
  [PSOPrecacheMaterial.cpp](../../../../Engine/Source/Runtime/Engine/Private/PSOPrecacheMaterial.cpp).
  Keep the material alive locally through collection and submission. Store
  only non-owning material identity in the entry. Remove the material field
  and last-drop pass from `FMaterialPSOChange`. Preserve reentrant collection
  checks and allow native jobs to finish after material retirement.
- [x] Consolidate GT release through `BeginDestroy`, `ReleaseCompilationResources`,
  accepted program replacement and effective property changes. Drain
  registrations before dropping resource ownership even if the shader map
  was already cleared. Prevent new requests on detached resources. Keep live
  edit notifications separate from silent destruction. Remove destructor
  detachment once the GT paths are exhaustive. A debug assertion may check
  empty registration at final deletion.
- [x] Replace `PumpDropsPendingMaterialReferenceOutsideManagerLock` with
  tests using the actual asset path. Gate compilation, drop caller parameters,
  verify the manager adds no pending material owner, then detach while a proxy
  or queued command still retains the resource. Check cached counts before
  final deletion, no teardown callback, no second release and no late revival.
  Exercise graphics and compute ownership and a surviving peer.

Exit when no native wait pins a material and PSO retirement finishes on GT
independently of the thread that ultimately deletes the resource.

### Stage 2: B — Give Engine one manager and real request IDs

Depends on A. Migrate the shared API and all consumers together.

- [x] Move storage out of Renderer resources into Engine. Keep Renderer
  responsible for passing the collector and configuration, driving the pump
  and explicitly closing before device resources are released. Do not load
  Renderer from Engine cleanup. Verify close is idempotent and late detach
  cannot recreate the service.
- [x] Implement value-key lookup and direct ID lookup with one authoritative
  entry per effective request. Include material identity, feature level,
  frozen factory layout, pass options and relevant config and shader identity.
  Keep priority out of equality. Reserve the entry and register its ID once
  before calling out to collection. Recheck identity on return.
- [x] Store only IDs on the material. On removal, take the registered IDs
  and release through Engine. Retire the corresponding registrations on
  selective and full clear. Avoid nested material and manager lock inversion.
  Remove Work-to-manager links, self-detach, hash-based reverse lookup,
  global ID allocation and retired Work pruning.
- [x] Separate the numeric ID from any component completion result. Preserve
  rejection diagnostics, completed coverage after handles disappear and
  shared boosts. Update material, component, Renderer and test callers.
  Replace fixture-local manager assumptions with isolated setup and teardown
  of the Engine owner. Test reentrant clear followed by same-key readmission,
  churn, stale IDs, renderer-free teardown and close with surviving results.

Exit when only Engine owns entries, material lists contain no shared Work,
and no late operation can release a newer request.

### Stage 3: C — Unify retirement and simplify completion

Depends on B.

- [x] Use one entry removal operation for material release, config retirement,
  shader invalidation and close. Share cached release accounting with partial
  rejection and native failure. Keep successful acquisitions through completion.
  A failed result may retain diagnostics without owning cached pipelines.
- [x] Apply the proven lock order. Remove redundant change records, duplicate
  validity checks and per-request version ownership where active retirement
  provides equivalent visibility. Preserve immediate GT staleness before RT
  cleanup and prevent new-config requests from being swept with old ones.
  Keep pending-only polling unless completion scheduling replaces it.
- [x] Publish component-visible progress after release bookkeeping. Keep
  notifications reentrant and outside locks. Retire all affected material
  entries before live edit callbacks. Verify reset leaves peers subscribed,
  completion fires once and stale callbacks cannot publish obsolete proxies.
- [x] Adapt [PSO tests](../../../../Engine/Tests/Native/EngineTests/Private/PSOPrecacheTests.cpp)
  to assert sharing, recollection counts, independent retirement and diagnostic
  visibility instead of global ID order, sweep mechanics or Work lifetime.
  Retain duplicate Cached accounting, same-ID attempt upgrade, pending and
  failed release, config changes, reload, repeated close and validation tests.
- [x] Update runtime and test contracts, search for obsolete APIs and review
  the final diff. Record revision, presets, executed targets and gaps here.

Exit when the release path has one owner, callbacks cannot observe partially
retired material state and every acquisition balances under all tested paths.

## Validation

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Start with `RendererSceneContractTests` for admission and lifetime.
Add the owning material or GC suite identified in Stage 0 for real GT teardown.
Exercise `MeshPSOPrecacheVulkanTests`, `StaticMeshRenderPreparationVulkanTests`,
`RendererResourceReloadVulkanTests`, `WorldTests`, `WaterSurfaceRenderingVulkanTests`
and `ThumbnailVulkanTests` for sharing, invalidation and consumer readiness.
Build uncovered Editor consumers including `VolumetricCloudVulkanTests` and
`MeshPSOPrecacheVulkanQualificationTests` where affected. Check Game-only
`MaterialCookGameDrawTests` for cooked resource ownership and module lifetime.
Include a real Renderer startup and shutdown path with outstanding work. Use
the smallest sufficient targets for each stage and reuse unchanged evidence.

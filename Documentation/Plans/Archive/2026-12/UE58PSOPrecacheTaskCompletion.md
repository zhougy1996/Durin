# UE 5.8 Task-Based PSO Precache Completion Plan

Summary: Replace PSO precache polling and manual component notifications with shared RHI task dependencies and GameThread continuations.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Completed on `e143ae808` plus this change against local UE 5.8.2 CL 56702186.
This supersedes the transient wait tables and immediate retirement wake in
the [owner removal plan](UE58PSOPrecacheOwnerRemoval.md).

RHI shares its lazy dispatch publication task with precache callers. UE uses
`FPipelineStateAsync::GetCompletionEvent` and `AsyncCompileEvent`. Durin
keeps `GetCompletionTask` private. Material submission still returns IDs.
`GetCompletionTasks` snapshots prerequisites in one manager lock, similar to
UE's `GetPrecacheRequestsCompletePrereqs`. UE usually passes the events from
submission directly to components. No Core scheduler changes were needed.

Launch installs the GameThread executor and shuts down RHI before draining
workers. Process shutdown retains module code. Component tasks skip exit
before resolving weak objects. Three worker-only test hosts failed named
task admission. Enabling their GameThread executor resolved the failures.
Engine, plugins and Sandbox have no remaining callers of the deleted APIs.

## Validation

- `Win64-Debug-DurinEditor` passed 22 distinct targets across the initial
  run and targeted reruns. Coverage includes RHI sharing and cancellation,
  Vulkan integration, shared and reentrant material completion, component
  replacement, two worlds, renderer recovery, thumbnails and editor consumers.
  The final three affected suites passed again without synthetic renderer
  frames. The Game host fixture checks delivery with ordinary task servicing.
- `Win64-Debug-DurinGame` passed `MaterialGamePreparationTests`. Both presets
  built `Launch`. `MaterialCookGameDrawTests`, `VolumetricCloudVulkanTests`,
  `MeshPSOPrecacheVulkanQualificationTests` and `VulkanCreationQualificationTests`
  received compile coverage only. No cooked replay or GPU qualification ran.
  ChainScale tracks optional warmups separately to avoid device-wide polling.
- Changed documents, the plan catalog including archives and Git whitespace
  checks passed. Existing archive link warnings are outside this change.

## Goal

RHI publishes native completion. Engine aggregates Required work per shared
material request. One GameThread task resumes each delayed component set.
Reuse [Core Tasks](../../../Runtime/Core/TaskSystem.md#dependencies-waiting-and-cpu-policy)
without a GraphEvent wrapper, blocking worker or replacement notification queue.
Keep shared compilation, priority boosts, material retention and draw fallback.

UE references under `Runtime/Engine` are `Private/PSOPrecacheMaterial.cpp:950`
for prerequisite aggregation and `Public/PSOPrecacheComponent.h:130-190`
for weak GameThread delivery and job-set identity.

## Implementation Stages

### Stage 0: Resolve lifetime and integration constraints

- [x] Trace Engine, plugin, Sandbox and test consumers. Verify the following
  boundaries before migrating A–D together. Record any conflicting caller here.

| Obstacle | Selected resolution |
| --- | --- |
| Retirement cannot detach an accepted task from its prerequisites. | Retire lookup and cached references immediately. Allow an existing delay to finish with native work. A replacement set proceeds independently. Drop tests requiring an early wake. |
| Collection can reenter before submission or retire its own entry. | Publish a shared event before collection. Seal it on every exit, including empty, failed and retired paths. Trigger outside manager locks. |
| Scheduler drain waits on external events. Engine modules can close before RHI exit. | Verify producer progress, GameThread servicing and callback code lifetime through teardown. Finish accepted callbacks before unloading their code. Never rely on cancellation to signal an event. |

### Stage 1: A — Expose shared RHI completion

- [x] Factor the lazy `Publication` acquisition in `RHIPipelineCreation.cpp`
  so dispatch and `FPSOPrecacheRequestResult` share a `Tasks::FTask`.
  Synchronize acquisition with terminal publication. Already settled work
  needs no dependency. Verify Ready, Failed and Canceled unblock all peers
  outside locks without retaining native resources or changing release counts.

### Stage 2: B — Aggregate material dependencies

- [x] With A, attach only outstanding Required tasks to one shared
  `Tasks::FTaskEvent` per material request. Finish adding prerequisites
  before `Trigger()`. Return the same completion to deduplicated callers.
  Derive readiness from the task on demand. Retain IDs for boosts and cached
  releases. Verify optional work and skipped inputs never delay publication.

### Stage 3: C — Schedule component completion

- [x] With B, launch one `GameThreadNormalPri` continuation for a registered
  delayed set with pending dependencies. Capture a weak component and local
  job-set identity. Reset or unregister invalidates old callbacks without
  canceling shared work. Empty, settled, PostLoad-only and AlwaysCreate sets
  schedule nothing.
- [x] Recheck the current set, live scene, registration and proxy absence.
  Respect queued structural updates. Resume through `CreateRenderState`
  without recollection. Verify a stale callback cannot publish a replacement.

### Stage 4: D — Delete polling and manual delivery

- [x] Once C delivers, remove entry `Poll`, the manager pending scan and
  `Pump`, Renderer frame hook, `Waiters`, `Remaining`, `Completed`, subscription
  and signal methods, component waiting owner and World completion drain.
  Remove PSO-specific polling from hosts and fixtures. Verify completion
  with ordinary task servicing alone, without a Renderer frame or World flush.
  Preserve unrelated draw-cache maintenance and structural World updates.

### Stage 5: E — Migrate contracts and prove behavior

- [x] Replace pump-dependent tests with controlled task completion. Cover
  duplicate IDs, shared peers, partial failure, reentrant collection, retirement,
  unregister, two worlds, preview hosts and shutdown with work in flight.
  Confirm unchanged scene membership on invalidation and actual drawing after
  fallback. Update [load preparation](../../../Runtime/Rendering/Pipeline/LoadPreparation.md)
  and [test guidance](../../../Development/Build/NativeTestAuthoring.md).
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Cover RHIPipelineCreationTests, RHICommandListTests,
  RendererSceneContractTests, MeshPSOPrecacheVulkanTests, WorldTests,
  ThumbnailVulkanTests and affected consumers. Check Game host delivery
  separately from Editor previews. Record tested revision, presets, results
  and gaps. Validate changed documents and the plan catalog including archives.

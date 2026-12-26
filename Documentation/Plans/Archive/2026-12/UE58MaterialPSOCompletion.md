# UE 5.8 Material PSO Completion Plan

Summary: Remove FMaterialPSOPrecacheWork and persistent observers while preserving shared compilation and one game-thread completion per component job set.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Completed against Durin `f0abd8e82` plus this commit and local UE 5.8.2 CL 56702186.
Engine and Sandbox searches found direct Renderer and cooked requests,
automatic primitives and preview copies. The old synchronous Changed callback
interpreted a rejected zero ID as stale and requeued it on every tick.
Shared peers already reused one admission. The ABI and callers migrate together.

RHI observations have no GraphEvent prerequisite. Under one manager mutex,
register only pending IDs and count unique dependencies per weak owner.
The final transition queues the owner once. RT shutdown can clear the same
table without touching objects. This replaces the proposed terminal ID queue
and GT reverse index. One current set per component plus GT reset before
replacement removes the need for a second job sequence. Delivery rechecks
the current IDs and proxy on GT. Registration racing a terminal transition
either joins the wait or sees the settled state inline. No partial wakeups.

Live material release checks affected bindings after unlocking, before
detaching the resource. Batch updates handle reparenting and rejected
owners. Registration checks stale PostLoad coverage. Settings publication
and full invalidation flag a single global GT refresh. Version-filtered RT
cleanup cannot retire newer coverage. Diagnostics expire on retirement.
Tests now observe admission errors, native references, readiness and scene
publication instead of arbitrary callback reentry and cumulative progress.

Validation on Win64-Debug-DurinEditor passed all 15 targets listed below.
RendererSceneContractTests and MeshPSOPrecacheVulkanTests passed again after
the final test edits. The regression uses a deliberately mismatched Renderer
snapshot for eight ticks, then settings and material edits. Nested collection
forces a duplicate ID and out-of-order completion with a peer replaced before
dispatch. RHI tests in the scene suite cover boosts, duplicate cached releases
and failure. Real Vulkan coverage includes shutdown and material withdrawal.

- RendererSceneContractTests, MeshPSOPrecacheVulkanTests,
  StaticMeshRenderPreparationVulkanTests, RendererResourceReloadVulkanTests,
  WorldTests, WaterSurfaceRenderingVulkanTests, MaterialRuntimeTests,
  StaticMeshTests and ThumbnailVulkanTests
- ThumbnailTests, MaterialThumbnailTests, TextureThumbnailTests,
  StaticMeshThumbnailTests, EditorShellTests and ContentBrowserWorkflowTests

Win64-Debug-DurinGame passed MaterialGamePreparationTests. Build-only
coverage includes MaterialCookGameDrawTests on Game and
MeshPSOPrecacheVulkanQualificationTests and VolumetricCloudVulkanTests on
Editor. GPU timing and cooked-corpus qualification were not run. No
per-frame owner scan was added. Cost of affected-binding discovery during
large material update batches was not benchmarked.

## Goal

Engine owns material request state, key and ID lookup, priority, diagnostics,
active required waits and cached acquisitions. RHI owns shared compilation
and native inputs. Renderer supplies collectors and drives completion.
Components hold lightweight request IDs and one current job set. GT means
game thread and RT means render thread.

A component needs one completion when its required dependencies settle.
Subsequent edits and reloads belong to material and renderer invalidation.
A completed request retains no component, callback or subscription. Preserve
completed coverage while the material owns the request, even after every
component resets. No replacement shared status object, permanent reverse
subscription map, per-frame scan of registered components or device generation.

## UE reference and target behavior

UE paths are relative to `Engine/Source/Runtime/Engine`.

| Local UE evidence | Durin decision |
| --- | --- |
| `Private/PSOPrecacheMaterial.cpp:213–284,777–845` keeps state and priority in the manager, joins equal requests and uses compile prerequisites. | Keep one authoritative entry under the manager lock. Observe native attempts in the existing RT pump. Publish terminal transitions only. |
| `Public/PSOPrecacheComponent.h:129–190` schedules one GT task after all events, resolves a weak component and marks an empty set complete immediately. | Use weak component identity and a job-set number. Aggregate unique required dependencies once. Skip completion scheduling for AlwaysCreate when nothing depends on it. |
| `Private/Components/PrimitiveComponent.cpp:5437–5448` and `Private/LevelTick.cpp:919–930` route completion through World render-state updates. | Revalidate the job set on GT and use the existing deferred scene update path. Preserve Durin's stricter failure and stale proxy gates. |
| `Private/PSOPrecache.cpp:291–307` and `Private/PSOPrecacheMaterial.cpp:799–824` propagate an actual priority increase. | Apply initial priority at submission and forward only increases to still-active required waits. Optional work stays Low. |

### State and delivery rules

| Situation | Required behavior |
| --- | --- |
| Waiting for Renderer, RHI or an unfinished material program | Keep explicit unsubmitted demand eligible for retry. |
| Admission rejected before allocation | Return an error without a fake pending ID. Stop automatic retries until an external change warrants a new attempt. |
| Admitted and pending | Join by effective key. Read state by ID. Preserve one wait per current required attempt and one release per cached acquisition. |
| Required failure | Release acquired references before publishing failure. Preserve actionable diagnostics for the live request or copy the error to its consumer. Never authorize a delayed proxy. |
| All required work ready, including empty or optional-only sets | Allow immediate readiness without a callback per request. For asynchronous work, complete the current component job set once on GT. |
| Retired ID or outdated configuration | Report stale. Never allow an obsolete completion to satisfy another set. Recollect only for affected, live owners. |
| Component reset, unregister or destruction | Drop that component's pending interest. Leave shared compilation, peer completion and material retention intact. |

Prefer an existing one-shot task prerequisite if it can represent RHI
completion without blocking a worker. Otherwise RT queues only terminal IDs
for GT. GT associates pending IDs with weak component keys and job sets only
while waiting. Register and check terminal state without a lost-wakeup window.
A completion racing registration must either be observed immediately or
delivered once. Deduplicate repeated IDs and ignore already-consumed signals.
Drain or remove transient associations on completion, failure, retirement,
reset and shutdown. Never invoke user code with manager or RHI locks held.

## Obstacles and resolution

| Evidence and impact | Resolution and proof |
| --- | --- |
| [Rejected requests](../../../../Engine/Source/Runtime/Engine/Private/PSOPrecacheMaterial.cpp#L29) have no valid ID. [Primitive submission](../../../../Engine/Source/Runtime/Engine/Private/Components/PrimitiveComponentPSOPrecache.cpp#L93) treats every non-current handle as stale in both the callback and tick. Immediate subscription can schedule a terminal rejection again. | Reproduce first. Use explicit outcomes and count submissions across ticks. Verify retry resumes only on real edits or readiness changes. |
| [MaterialUpdateContext](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialUpdateContext.cpp#L53) currently dirties precached primitives on parent change. A completed subscriber today can remove a visible proxy synchronously on a GT edit. | Extend the [affected primitive query](../../../Runtime/Rendering/Materials/MaterialQueries.md#component-queries) to all relevant structural transitions as needed. Include withheld proxies, descendants and the former binding. Prove the next draw cannot use obsolete coverage. |
| GT settings change before RT retirement. Shader reload and full invalidation may originate on RT. PostLoad owners can lack a scene. | Trace each producer. Invalidate readiness immediately, marshal affected refreshes to GT and use existing weak automatic-owner tracking for global changes only. Preserve paused, preview and policy-disabled behavior without permanent per-request listeners. |
| Durin has no demonstrated direct equivalent of UE's compile GraphEvent at this boundary. Component registration can race a pump or reenter collection. | Select the one-shot delivery route in Stage 0. Exercise completion before, during and after registration, duplicate signals, replacement and shutdown. Do not block GT, RT or compilation workers. |
| Old tests expect failure after retirement, arbitrary reentrant callbacks and precise notification counts. [Thumbnail preview](../../../../Engine/Source/Editor/DurinEd/Private/Thumbnail/ThumbnailPreviewScene.cpp#L119) copies handles even though they no longer own pipelines. | Audit consumers across Engine and Sandbox. Replace assertions about internals with observable admission, diagnostics, readiness, reference counts and scene publication. Keep useful errors without keeping a retired entry alive. |

If a selected route cannot satisfy a gate, record the failing caller or thread
sequence, impact and recommended resolution before proceeding. Retaining Work
or reintroducing continuous observation does not meet the goal.

## Implementation Stages

### Stage 0: Trace consumers and choose the completion route

- [x] Search every project declared in `Durin.dworkspace` for Work, request
  handles, progress fields, job-set APIs, boosts, notifications and test hooks.
  Trace GT submission, RT pumping, invalidation, component registration and
  renderer shutdown. Identify direct consumers without a component owner.
- [x] Record the one-shot scheduling primitive, synchronization boundary,
  diagnostic lifetime, and invalidation producer for each supported change.
  Locate the earliest safe proxy withdrawal or recreation point. Capture a
  rejection retry regression and a shared component baseline.

Exit when every current notification has a named replacement or a documented
reason for removal.

### Stage 1: A — Fix terminal outcomes and remove unused progress contracts

Depends on Stage 0.

- [x] Separate rejection, terminal failure, stale coverage and unsubmitted
  demand in both automatic submission and owner processing. Test repeated
  ticks, mixed accepted and rejected inputs, and recovery on a real edit.
- [x] Replace public progress counts and redundant readiness flags with
  state and diagnostic queries. Move necessary count assertions to collector
  or RHI evidence. Remove thumbnail request copies, their accessors and
  ownership assertions. Preserve thumbnail readiness and failure reporting.
- [x] Forward boosts only on an effective increase. Test reentrant boosts
  during collection, repeated ticks, peer promotion and optional priority.

Exit when a terminal rejection cannot loop, intermediate counts do not wake
components and unchanged priorities cause no RHI boost calls.

### Stage 2: B — Make the manager the sole state publisher

Depends on A.

- [x] Move phase, priority, error and mutable counters into the authoritative
  manager entry. Query by numeric ID under existing synchronization. Batch
  component queries when needed. Remove multi-atomic snapshot assembly,
  atomic shared diagnostics and CAS priority updates.
- [x] Define missing-ID and config/reload staleness at lookup. Preserve the
  reentrant admission ID check, shared failures, cached release ordering and
  completed coverage. Keep any temporary Work usage limited to delivery
  during the migration. Do not create a parallel state cache.

Exit when readers cannot observe a partially published terminal result and
the component can evaluate readiness using IDs without shared Work state.

### Stage 3: C — Deliver one completion per component job set

Depends on B.

- [x] Replace per-request immediate callbacks and partial progress events
  with the selected aggregate completion route. Resolve empty sets inline.
  Keep failure and retirement from publishing success. Preserve GT-only
  owner resolution, stale job rejection and priority promotion.
- [x] Remove the generic Finished/Changed pair, callback-driven Poll and
  unused public job-set setters or getters. Retain only the job identity and
  completion bookkeeping used by production. Isolate the old invalidation
  path until D covers its producers.
- [x] Test shared requests, duplicate IDs, out-of-order completion, reset of
  one peer, owner destruction, replacement before GT dispatch and no redundant
  proxy creation. Verify AlwaysCreate, delayed proxies and optional-only work.

Exit when asynchronous completion reaches each current waiting component once
and no component requires per-request progress callbacks.

### Stage 4: D — Move invalidation to material and renderer updates

Depends on C. Replace each old invalidation producer and its consumer together.

- [x] Route accepted program changes, effective depth or sky policy changes,
  reparenting, detach and recovery through targeted material updates. Check
  registered, withheld and unsubmitted owners. Preserve unaffected peers,
  numeric edits and unchanged publication without unnecessary recollection.
- [x] Route settings changes, shader reload, global clear and shutdown
  through Renderer and GT owner processing. Verify old and new settings can
  overlap safely, disabled policy does not withdraw a visible proxy, and
  closing the manager never schedules fresh work.
- [x] Delete persistent Subscribe, notification lists and mutexes,
  subscription tokens, CompletionEpoch and generic owner callback queues.
  Keep only transient completion delivery. Verify no retained listeners
  after readiness and no per-frame scan of all owners.

Exit when a completed request has no observers and live edits still prevent
obsolete proxies from drawing, including preview and paused worlds.

### Stage 5: E — Delete Work and finish the consumer migration

Depends on D. Deletion is mandatory.

- [x] Delete `FMaterialPSOPrecacheWork`, shared request wrappers, temporary
  bridges and obsolete tests. Migrate material, Renderer, component,
  thumbnail, Game and test APIs to numeric IDs, explicit admission errors
  and component completion. Remove stale comments and test-only accessors.
- [x] Search all project roots for removed symbols and equivalent ownership
  or callback protocols under other names. Verify bounded live entries and
  pending waiters across churn, repeated invalidation and late teardown.
- [x] Update [material and component contracts](../../../Runtime/Rendering/Pipeline/LoadPreparation.md#material-requests),
  material update guidance and affected test contracts. Review the diff
  and record final validation evidence and remaining gaps here.

Exit when no shared Work or long-lived observer protocol remains, shared
compilation and component completion pass their gates, and real Renderer
shutdown drains retained references before RHI exit.

## Validation

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Start with `RendererSceneContractTests` for state, sharing and
completion races. Use `MaterialRuntimeTests`, `WorldTests`,
`MeshPSOPrecacheVulkanTests`, `StaticMeshRenderPreparationVulkanTests`,
`RendererResourceReloadVulkanTests` and `ThumbnailVulkanTests` for edits,
proxy publication, shutdown and preview behavior. Add affected thumbnail
and editor targets identified in Stage 0. Check Game-only
`MaterialCookGameDrawTests` for cooked consumers and build
`MeshPSOPrecacheVulkanQualificationTests` if its progress assertions change.
Choose the smallest sufficient targets per stage. Record the tested revision,
preset, actual runs, build-only coverage and unexecuted qualification gates.
Validate changed documents and the plan catalog including archives.

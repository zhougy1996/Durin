# UE 5.8 Material PSO Precache Ownership Plan

Summary: Move PSO ownership into the material request manager and remove the public owning batch.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Design selected against Durin `70fa3403f` and the local UE 5.8 source.
Stages 0–3 complete. Engine and Sandbox searches found no production cached
optional owner. Water is the only non-material production caller. Direct
Vulkan tests cover single warmups, shadow validation and cloud descriptions.
Replaced exact one-per-batch and optional ownership assertions while preserving
required attempt upgrades, shared failures and release before notification.

The manager mutex serializes admission after collection, pumping and retirement.
Register the material against its issuing manager through a weak link.
Detach acquired IDs and pending material references under the lock, then
release IDs and drop final material references outside it before notifying.
This prevents a last material drop in pending-list removal from reentering
the same lock. Destruction is silent. Close retires all entries before RHI exit.

Verification on Windows x64 Debug at `6cb3b63ef` plus the implementation
and test changes in this commit. Only documentation changed after the runs.

- All seven Editor targets passed together. These were
  `RendererSceneContractTests`, `MeshPSOPrecacheVulkanTests`,
  `StaticMeshRenderPreparationVulkanTests`, `RendererResourceReloadVulkanTests`,
  `WorldTests`, `WaterSurfaceRenderingVulkanTests` and `ThumbnailVulkanTests`.
  Parent and child sharing showed two references, one after child retirement
  and zero after manager close.
- Build only for Editor `VolumetricCloudVulkanTests` and
  `MeshPSOPrecacheVulkanQualificationTests`, and Game `MaterialCookGameDrawTests`.
  No hosted qualification or performance run.
- The pending reference test reenters the manager on last drop through a
  separate control block around an accepted resource. Direct construction in
  tests would require the private Engine `CaptureGraph` symbol. The asset keeps
  its own resource, so silent destruction was verified by inspecting the
  destructor and detach path. Material edits exercise actual retirement.
- Diff review and searches across Engine, Sandbox and runtime documentation
  found no remaining uses of the removed public APIs. DocTool checks cover
  changed documents and plans including the archive.

## Goal

Make the Engine material request manager responsible for acquiring, tracking
and releasing cached PSOs. A material registers its requests for retirement.
Components observe shared work and subscribe to completion. Renderer supplies
descriptions and drives the manager. RHI owns canonical PSO identity, shared
compilation and reference counts. Vulkan owns native residency.

Remove `FPSOPrecacheBatch`, its destructor protocol, the atomic batch pointer
and the public owning submission API. Do not replace them with an equivalent
heap object, a second PSO identity cache or per-component ownership.

## UE reference and intended differences

Paths below are relative to UE 5.8 `Engine/Source/Runtime`.

| UE evidence | Decision for Durin |
| --- | --- |
| `Engine/Private/PSOPrecache.cpp` lines 230–284 submits descriptors and returns unique required results. | Keep submission and validation together in Engine. Only required work gates readiness. The material manager takes ownership as each admission succeeds. |
| `Engine/Private/PSOPrecacheMaterial.cpp` lines 213–278, 370–416 and 785–824 share equivalent material requests and separate active results from completed IDs. | Reuse one manager entry per effective material request. Keep full observations only while needed. Preserve Durin's diagnostics, shared priority and component notifications. |
| `Engine/Private/Materials/MaterialShared.cpp` lines 2595–2606 and 3339–3346 registers material request IDs and releases them during destruction. `Engine/Private/PSOPrecacheMaterial.cpp` lines 421–464 and 532–577 releases on removal and manager clear. | Material replacement, destruction and manager invalidation all retire the same entry. Component handles may outlive retirement without retaining a PSO. |
| `RHI/Private/PipelineStateCache.cpp` lines 2796–2826 and 3067–3117 counts cached admissions. `RHI/Public/PipelineStateCache.h` lines 122–135 compares results by ID and event. | Result uniqueness cannot establish ownership multiplicity. Record every successful acquisition that requires release. Do not infer a UE leak from the static comparison. |

Scope excludes changes to driver residency, global keep-until-used policy,
vendor settings, device generations and independent cancellation. Retain
Durin's default `Uncached` mode. Enabling cached collection broadly needs a
separate workload and memory decision.

## Target contracts

| Description | Readiness | Ownership |
| --- | --- | --- |
| Required, Uncached | Track the required attempt | None |
| Required, Cached | Track the required attempt | One release per result with `RequiresRelease()` |
| Optional, either mode | Submit at Low priority without waiting | Normalize to Uncached before admission |

Optional normalization is a deliberate Durin policy change. UE filters returned
results by `bRequired` but forwards the requested mode. Durin previously tested
optional retention. No production collector in Engine or Sandbox selected it
at the baseline. Stage 0 confirmed this in both projects.

- Keep one active wait per required RHI ID. A later required cached admission
  may restart compilation under the same ID. Observe the current attempt,
  preserve earlier callers' observations and count a shared failure once.
  Optional submissions cannot replace a required wait.
- Separate wait uniqueness from release accounting. The manager entry owns
  active required observations and a list of acquired IDs. Append each owed
  ID immediately, including duplicates and pending requests. Completing a wait
  drops its observation without changing ownership. This avoids moving a
  release obligation between arrays when compilation completes.
- Remove the one-reference-per-batch guarantee and immediate duplicate
  give-back. Two cached admissions may hold two references to one result.
  Rejoining an existing material request performs no new RHI admission.
  Releases from one material must leave other owners intact.
- Preserve per-description validation, required rejection, optional
  diagnostics, and the distinction between submitted descriptions and
  unique pending or failed results. Keep the current required-first order
  during migration. Do not add a public ordering guarantee.

## Obstacles and resolution

| Evidence in Durin | Risk | Resolution and proof |
| --- | --- | --- |
| `PSOPrecacheMaterial.cpp` stores the batch in `TAtomicSharedPtr`. The render-thread pump loads it while material release can detach it. | Replacing it with unguarded vectors can race, double-release or invalidate an iterator. | Serialize manager entry mutation. Detach owned IDs once under synchronization, then release outside the lock before notifying subscribers. Exercise retirement while work is pending. |
| `FState::Pending` holds a strong material reference. Pump, invalidation and close erase pending entries under the manager mutex. | Dropping the last material reference under that lock can reenter teardown and deadlock. | Move final material drops outside the lock. Destructors must not invoke component callbacks. Test last-owner teardown and callback reentry. |
| `FMaterial::ReleasePSOPrecacheData` and the destructor run independently of Renderer lifetime. Request handles share `FMaterialPSOPrecacheWork`. | A raw manager pointer can dangle. Waiting for the last handle can pin cached PSOs after material retirement. | Use a lifetime-safe registration tied to the issuing manager, for example a weak manager-state reference and material request ID. Close drains entries before RHI shutdown. A later material teardown must be harmless. |
| Collection runs outside the lock and may reenter or invalidate the manager. An admission can fail after earlier cached requests succeeded. | Retired work can be republished or an acquired ID lost on failure. | Register before collecting and recheck currentness before submission. Reserve release storage before acquiring. Record acquisitions before fallible wait bookkeeping. Route rejection, exceptions and native failure through the same cleanup path. |
| RHI assigns IDs after canonical key construction. Engine cannot deduplicate by collector or raw initializer alone. | A second identity implementation can merge distinct PSOs or miss equivalent keys. | Deduplicate waits by returned ID. Defer submission deduplication until measured duplicate cost justifies an RHI-owned solution. |
| `SingleLayerWaterRendering.cpp` and direct test callers consume the owning batch outside the manager. | Removing the type can bypass validation, lose admission errors or introduce an ownerless cached request. | Provide a non-owning uncached submission path with the same validation and error semantics. Water accepts Pending and skips rejected, failed or canceled work. |

If a production caller needs optional retention, or teardown cannot be made
safe within the manager lifetime, record the caller or lock sequence and
resolve that decision before changing the affected contract. Do not silently
restore batch ownership or drop a release obligation.

## Implementation Stages

### Stage 0: Establish ownership and teardown boundaries

- [x] Search source and test roots of every project in `Durin.dworkspace`
  for batch APIs, mode assignments, retained results and material teardown.
  Identify any new owner outside the material path.
- [x] Trace admission, pump, reentrant collection, material replacement,
  last material drop, configuration retirement, shader reload and Renderer
  close. Record the synchronization boundary and the order of final drops,
  RHI releases and notifications before migrating storage.
- [x] Identify tests that enforce superseded contracts separately from
  tests of shared compilation, diagnostic visibility and consumer readiness.

Exit when every acquisition has a named owner and every removal path has a
safe release point, including manager shutdown before material destruction.

### Stage 1: Separate uncached submission from material ownership

Depends on Stage 0.

- [x] Factor shared submission and validation in `Engine/Private/PSOPrecache.cpp`.
  Keep RHI dispatch and validation rules in one place. Expose only the
  non-owning operations needed by callers outside material management.
- [x] Migrate Water and direct uncached callers. Preserve validation for
  admitted, rejected and unsubmitted descriptions and nonblocking behavior.
  Move tests of material ownership to the manager or direct RHI boundary.
- [x] Normalize optional input to Uncached and migrate its contract tests.
  Prove mixed required and optional descriptions of one ID cannot lower
  priority, change the required observation or acquire an optional reference.

Exit when no non-material caller needs an owning batch and no optional
submission incurs a release obligation.

### Stage 2: Transfer cached references to the material manager

Depends on Stage 1. Land storage, release paths and affected callers together.

- [x] Put pending observations and acquired IDs in manager-controlled
  request storage. Keep component-visible progress and notifications
  independent of that storage. Preserve material request sharing and
  completed coverage after all component handles are dropped.
- [x] Register material ownership and implement one retirement path for
  partial rejection, failure, replacement, destruction, invalidation and
  close. Release each acquired ID once, including repeated IDs. Successful
  completion retains acquired IDs until retirement.
- [x] Remove `FPSOPrecacheBatch`, `RequestPrecachePSOs` as an owning API,
  `HasRetainedPSOs`, batch atomic publication, duplicate reference flags and
  immediate duplicate releases. Remove obsolete test fixtures and comments.
- [x] Update [material requests](../../../Runtime/Rendering/Pipeline/LoadPreparation.md#material-requests)
  and [RHI ownership](../../../Runtime/Rendering/Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding)
  with the implementation. Keep the direct RHI release contract intact.

Exit when all owners release deterministically and retained IDs cannot
escape through borrowed completion results.

### Stage 3: Verify sharing, retirement and integration

Depends on Stage 2. Add regression tests alongside the relevant changes.

- [x] Cover duplicate cached descriptions and two materials sharing one
  PSO. Retire each independently, verify the survivor still owns its result,
  and verify the count returns to its starting value on final retirement.
  Include an uncached-to-cached restart under the same ID.
- [x] Cover pending release, partial rejection, native failure, reentrant
  invalidation, repeated close and teardown with surviving request handles.
  Verify release before notification and no callbacks during destruction.
- [x] Verify component reset leaves peers subscribed, completion fires once,
  late callbacks cannot publish obsolete proxies and validation still
  distinguishes pending, failed and successful coverage.
- [x] Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  guidance. Start with `RendererSceneContractTests`, `MeshPSOPrecacheVulkanTests`,
  `StaticMeshRenderPreparationVulkanTests`, `RendererResourceReloadVulkanTests`
  and `WorldTests`. Check the affected Water and thumbnail consumers and
  compile uncovered consumers such as `VolumetricCloudVulkanTests`,
  `MeshPSOPrecacheVulkanQualificationTests` and Game-only
  `MaterialCookGameDrawTests` where applicable. Adjust to Stage 0 findings.
- [x] Review the diff, search for obsolete symbols and assumptions, validate
  changed documents and record actual test results and any gaps.

Exit when the manager owns material retention end to end, consumers build
against the replacement interfaces and the surviving guarantees have passed
their relevant checks.

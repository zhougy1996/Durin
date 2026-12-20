# UE Material Render Proxy Ownership Plan

Summary: Make material owners responsible for ending asset access, simplify proxy retirement and remove redundant strong references from rendering consumers.

Last reviewed: 2026-12-20

Status: Active
Completed:

## Current Status

Planned against Durin `4b5ae5c0d` and local UE 5.8.2 (CL 56702186).
Stage 0 is next. The [dispatch cleanup](UEMaterialRenderProxyUpdateDispatch.md#current-status)
established ordered installation and independent Uniform demand.
[Material proxy lifetime Stages 0–3](UEMaterialProxyLifetimeCleanup.md#implementation-stages)
established texture borrow and GC ordering. Its remaining pointer, collector
and object index work is independent.

Durin exposes a counted proxy to scenes, view snapshots, mesh batches and
queued commands. The last reference can outlive the asset. The proxy also
holds borrowed texture inputs, its current material resource and evaluated
bindings. This couples four different questions. Who may publish? When
must asset reads stop? Who keeps the proxy address valid? What must an
already prepared draw retain? Answer each at its actual use site before
removing a reference.

### UE reference points

Under UE `Engine/Source/Runtime/Engine`:

- `Public/Materials/MaterialInterface.h:725` and `Public/MeshBatch.h:372`
  expose borrowed proxies. `Public/Materials/MaterialRenderProxy.h:103`
  defines the proxy as a noncopyable render resource.
- `Private/Materials/MaterialInstance.cpp:180,3850–3931` and
  `Private/Materials/Material.cpp:421,6026–6106` order RT release,
  destruction readiness and final proxy deletion through the owner.
- `Private/Materials/MaterialRenderProxy.cpp:773–844` handles queued
  Uniform work and resource release. `Public/MaterialShared.h:2187–2257`
  treats compiled material resources separately.

Adopt owner-controlled retirement first. UE's borrowed pointers depend
on its destruction ordering. Durin must prove an equivalent lifetime for
each consumer, including configured previews and parallel recording.

## Goal

| Boundary | Responsibility | Contract to remove |
|---|---|---|
| Game thread begins destruction | Close acquisition and publication before cancellation callbacks | Separate `bAcceptingMaterialProxyPublications` state |
| RT processes owner release | End texture borrows and future evaluation for every owned entry | Public authority for any reference holder to retire a proxy |
| Device resource release | Drop device state while a live owner can request it again | Treating RHI release as permanent retirement |
| Last proxy reference | Safely detach outstanding deferred work and hand storage to existing deletion machinery | Repeated cancellation and redundant proxy-specific forwarding |
| New draw after retirement | Fall back or skip according to the pass | Test requirement that retired proxies expose the old material, subject to Stage 3 |
| Capture, view and draw | Retain only what outlives its producer | Double ownership adapters and unproven intermediate strong references |

Keep `bOwnerReleased` on the render thread until a replacement is proven
safe for late queued work. Preserve prior Uniform demand across a mapless
drain, per-scene slot counts, active compilation demand and the texture
destruction fence. Reference count alone cannot establish any of these.
Keep default and pinned entries distinct. Introduce no owner token, new
handle hierarchy, reverse registry, GC root, generation or global flush.

**Scope boundary.** RenderCore's general deferred destruction is outside
this plan. Leave `DeleteRenderResource`, `BeginCleanupRenderResource`,
`FDeferredRenderResourceCleanup`, `PendingCleanup`, shutdown diagnostics
and command scheduling semantics unchanged. Any redesign needs separate
evidence across resource families. It is neither a dependency nor an
acceptance gate. The view ownership audit may touch `SceneView.h` while
preserving the RenderCore to Engine module boundary.

## Implementation Stages

### Stage 0: Establish lifetime evidence and retirement tests

- [ ] Trace Engine, its plugins, Sandbox and RoadWeaver. Include the proxy
  alias, direct `TRefCountPtr`, `shared_ptr`, raw pointers, lambda captures,
  default slots and standalone fixtures. For each consumer record its
  owner, last read, thread, invalidation point and whether it can outlive
  the owner. Trace proxy, `FMaterial`, Uniform range and RHI ownership separately.
- [ ] Trace normal GC, forced reference elimination, same-address object
  replacement, pre-start and stopped queues. Check all direct
  `BeginDestroy` callers. Identify callbacks capable of reacquiring or
  publishing during cancellation. Include a live child of a dying parent.
- [ ] Characterize last release on GT and RT with and without initialized
  resources. Include owner release with an outstanding draw, last release
  without an owner command, a mapless request, cancellation during drain
  and repeated release. Distinguish inline RT command execution from
  explicitly deferred deletion. Use temporary traces and existing tests.
- [ ] Identify every production consumer of a retired installation.
  Separate test-only assertions about pointer survival from required draw
  output. Record the decisions for Stages 3–5 in Current Status.

Exit with a borrower inventory and reproducible observations of the last
asset read, last proxy use and final destruction. Land new failing cases
with their fixes.

### Stage 1: Use object destruction state for game-thread admission

Depends on Stage 0. Keep the RT boundary unchanged.

- [ ] Verify `ObjectLifecycle.cpp` and `DObjectGlobals.cpp` set
  `BeginDestroyed` before calling the material override. Migrate any
  direct test bypass to the real lifecycle.
- [ ] Delete `bAcceptingMaterialProxyPublications` and its assignment.
  Use the existing destruction flag at acquisition and publication
  boundaries in `MaterialInterface.cpp` and `MaterialProgramPreparation.cpp`.
  Remove duplicate checks behind `IsValid` in `MaterialUpdateContext.cpp`.
  Preserve the earlier Garbage phase and reachable-owner GC repair.
- [ ] Verify cancellation reentrancy, private loading roots, duplicate
  and overwrite behavior, inactive configurations and rejection of late
  proxy acquisition. Do not read UObject flags from the render thread.

Exit with one GT destruction authority and no change in admission timing.

### Stage 2: Make retirement owner-only and simplify final release

Depends on Stage 1. Prioritize `DMaterialInterface::BeginDestroy` and
`MaterialRenderProxy.h/.cpp`.

- [ ] Remove public `ReleaseOwner_GameThread` access. Let the material
  owner transfer its default and pinned references to ordered RT cleanup.
  Prefer one command for the owned entries when it preserves ordering and
  avoids extra copies. Migrate standalone tests through real owners or
  existing private test access. Keep explicit termination for borrowed
  asset inputs and cover stopped rendering.
- [ ] Close RT admission before dropping parameters. Cancel demand even
  for uninitialized proxies outside the deferred set. Preserve live RHI
  restart, including the RDG reader wait and scene invalidation.
- [ ] Trace `Release`, `Retire_RenderThread`, `ReleaseResource` and
  `CancelCacheUniformExpressions`. Remove repeated queue erasure, state
  resets and forwarding where already covered. Keep cancellation before
  deletion for ownerless proxies. Retain the RT handoff if needed to
  remove raw pointers safely. An RT `EnqueueRenderCommand` runs inline.
- [ ] Test release of a peer while a drain holds a detached request set,
  queued updates on both sides of retirement, repeated retirement and
  final release on either thread. Preserve the last-use ordering of
  `DTexture::IsReadyForFinishDestroy` for both GC outer orders.

Exit when only the owner ends asset access, temporary reference drops
cannot retire a live owner and final storage deletion uses the existing
RenderCore path. Record any indispensable proxy-specific cleanup.

### Stage 3: Detach the installed material from retired proxies

Depends on Stage 2. Audit `GetMaterialNoFallback`, fallback selection,
post-process bypass, static draw reuse and default materials first.

- [ ] In `ResourcePublishesWithoutAProxyAndRetiresInCommandOrder`, replace
  the assumption that a retained retired proxy must return the old program
  with checks on actual consumers. Verify queued reads before retirement,
  rejection of new evaluation and eventual release after the last use.
- [ ] Prove that previously prepared draws retain their own material,
  shader map, Uniform range, texture and sampler through recording and
  replay. Distinguish a prepared CPU description from a submitted draw.
  If a consumer still borrows the installation, name it and establish
  its lifetime before clearing `MaterialResource`.
- [ ] Reset the retired installation when safe. Verify new mesh selection
  falls back, post-process skips and cached draws cannot select stale
  data. Preserve late-write rejection even with a null resource. Keep
  independent `FMaterial::DeferredDelete` ordering.

Exit with no test-only retention guarantee. Document any required retained
resource and the exact operation that still uses it.

### Stage 4: Remove redundant view and mesh ownership

Depends on Stage 3. Migrate one proven boundary at a time.

- [ ] Trace `FViewportClient`, `FSceneViewSettings` and copied view
  families through submission. Remove the custom `shared_ptr` deleter
  wrapping `TRefCountPtr` in production and Vulkan fixtures where lifetime
  permits. Prefer a borrow backed by a named owner or one existing counted
  representation. Preserve incomplete-type support in RenderCore.
- [ ] Audit `FStaticMeshBatchCaptureContext::Materials`, batch and element
  proxy fields and `PublishedMaterials` against scene slots and selected
  fallback lifetime. Remove duplicate retention within synchronous
  capture. Keep independent providers and multi-material segments valid.
- [ ] Check `FStaticMeshBatchInputs`, `FMeshDrawDescription`, cached
  commands and queued publications across replacement, detach and
  parallel preparation. Remove strong references only where the owner
  demonstrably spans the last read. Preserve slot multiplicity and
  `ActiveBindings` semantics for scene and viewport demand.
- [ ] Exercise copied and destroyed viewports, stereo views, pinned
  previews, fallback substitution, static, spline and instanced meshes,
  dynamic providers, hit proxies and a draw retained across material GC.

Exit with each surviving strong reference justified by a concrete lifetime
gap. Record any adapter blocked by module layering and its consumers.

### Stage 5: Decide intrusive reference counting and verify ownership

Depends on Stage 4. Follow the [build](../Agents/BuildAndRun.md) and
[test](../Agents/Testing.md) workflows. Reuse unchanged evidence.

- [ ] Recheck the borrower inventory. Remove `FMaterialRenderProxyRef`,
  `ReferenceCount`, `AddRef`, `Release` and `GetRefCount` only if owner
  ordering now protects every asynchronous user. Otherwise retain a single
  counted model at proven boundaries and record why. Never infer last
  use by observing a reference count or insert a global wait to force it.
- [ ] Search all projects for retired APIs and compatibility wrappers.
  Validate material runtime, compile lifecycle, reload, preview, scene
  contracts, affected plugins and project consumers. Build Editor all
  for shared ABI changes that prevent bounded consumer coverage.
- [ ] Verify threaded and inline Vulkan with retained old and new draws,
  sampler changes, layout switches, owner release during incremental GC,
  rejected reload, RHI recreation and bounded startup and shutdown.
  Run Game preparation and draws with fresh cooked inputs if runtime
  inputs change. Report untested backends and avoid unmeasured speed claims.
- [ ] Update [Material System](../Runtime/Rendering/Materials/MaterialSystem.md#renderer-boundary),
  [static mesh publication](../Runtime/Rendering/Scene/StaticMeshBatchPublication.md)
  and affected [texture guidance](../Runtime/Assets/Families/TextureSystem.md).
  Record final revision, inputs, reports, deletions and retained exceptions.

Exit when every asset borrow ends in order, retained draws remain valid
and each remaining ownership mechanism has an identified consumer.

# UE Material Render Proxy Ownership Plan

Summary: Make material owners responsible for ending asset access, simplify proxy retirement and remove redundant strong references from rendering consumers.

Last reviewed: 2026-12-20

Status: Active
Completed:

## Current Status

Planned against Durin `4b5ae5c0d` and local UE 5.8.2 (CL 56702186).
Stages 0–4 complete. Stage 5 is next. The [dispatch cleanup](Archive/2026-12/UEMaterialRenderProxyUpdateDispatch.md#current-status)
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

### Lifetime evidence and decisions for Stages 3–5

Source search covered Engine source, plugins and tests, Sandbox and RoadWeaver,
including aliases, direct counted pointers, shared adapters and raw captures.
Only `AcquireRenderProxy` creates production proxies. Sandbox adds no separate
holder. RoadWeaver's viewport qualification drops its returned temporary.

| Holder | Last use and invalidation | Can survive asset destruction? |
| --- | --- | --- |
| Material default and pinned map | GT exchanges the map before cancellation. RT ends all borrows in one deferred command. Pre-start and stopped queues release locally. | The command owns its entries until it runs. |
| Structural, parameter and invalidation commands | Counted captures live through RT apply. Work before retirement sees the installation. Later work rejects the retired proxy. | Yes, including queued test writes. |
| Rooted default material | Per-level counted slots publish and clear in order. RT fallback borrows until selection. Shutdown queues the clear before unrooting. | Queued slots can outlast GT unrooting. |
| Mesh components, static, instanced, spline and Water primitives | GT transfers counted slots to scene proxies. RT uses them for depth, shadow, batch selection and updates until replacement or detach. Scene reference counts track bindings. | Yes, especially under forced GC. |
| Preview, viewport and copied view families | GT settings share one counted proxy reference via an alias. RT reads through pass setup or bypass. Slot changes end compile demand but copies can persist. | Yes. RenderCore has only a forward declaration. |
| Static and dynamic batches, capture and pass preparation | RT borrows capture keys and values from source batches and default slots, then freezes selected inputs and descriptions for workers. Group keys end with grouping. | Snapshots can persist through recording and outlive a provider update. |
| Raw deferred Uniform set and detached drain | RT checks demand before evaluation. Cancel on owner release, RHI release or final standalone drop. Deferred deletion keeps a canceled peer address valid through the drain. | Yes, briefly. No ownership in the set. |
| Standalone fixtures | Tests own counted CPU and device proxies. A fixture that borrows a texture orders private retirement before GC. Other fixtures end on last release. | Yes. No standalone production owner protocol is needed. |

GC and same-address reconstruction set `BeginDestroyed` before the override
(`ObjectLifecycle.cpp`, `DObjectGlobals.cpp`). No direct material bypass was
found. Earlier Garbage marking can still trigger reference repair for reachable
owners and their children, including private loading graphs. Compiler cancellation
can reenter acquisition. Broken-parent cleanup also republishes live children
and broadcasts parameter changes after discovery. The dying owner stays closed.

Stage 3 removed the old-map guarantee. No production reader requires the
retired installation. Default slots are cleared before unrooting. Static and
instanced selection resolve fallback through evaluation, shadow classification
checks stable depth first and post-process bypasses a missing installation.
The CPU-only representation can alias a layout inside the shader map, so
retirement drops it even when no RHI resource was initialized.

- `ResourcePublishesWithoutAProxyAndRetiresInCommandOrder` checks the last
  queued read, rejects non-null reinstallation and observes the weak resource
  expire while the proxy is still retained. `FMaterial::DeferredDelete` is
  unchanged.
- Static batch inputs and frozen descriptions retain the selected material
  and its RT shader map. A CPU description still needs a valid cache during
  Uniform resolution. The resolved range owns the buffer and its resource
  table. Cached commands borrow these bindings through recording. Scene
  invalidation waits for readers and removes commands before device release.
  RHI parameter commands retain shaders and resources through replay
  (`RHICommandList.cpp`, `FSetShaderParametersCommand` and `RetainBindings`).
- `OrderedSamplerChangesPreserveCompatibleDraws` retains actual batch inputs
  and the Uniform range across material GC for 2D and cube textures. It
  checks the old map, texture and sampler, releases those snapshots, reads
  the old target and checks new selection against the default slot.
  The post-process test compares a retired slot with an empty slot.

Unlike UE's owner-ordered deletion, Durin has no demonstrated owner completion
point covering copied views, external providers and pending submissions.
Keep the counted address through Stage 5 unless each gap is closed. The
last GT drop still needs an RT handoff to cancel an uninitialized CPU request.
RT deletion dispatch runs inline but actual storage cleanup is deferred.
No RenderCore cleanup change is needed.

### View and mesh ownership decisions

- `CalcSceneViewFamily` copies settings into view options. `BeginRenderingViewFamily`
  seals and moves the family into a render command. Preview, split and stereo
  views can outlive their client. A raw slot would dangle after client and
  asset destruction. Direct `TRefCountPtr` copies and destruction call proxy
  methods that RenderCore cannot see. Keep one Engine aliasing shared pointer
  per binding, shared by settings copies. Both custom deleters are gone.
  The Vulkan fixture now uses a temporary viewport that dies before rendering.
- `DrawMesh` borrows the request during submission. Only the static list
  entry retains it for future recapture, including recovery after fallback.
  Captured batches carry the selected inputs without the batch-wide request.
  Dynamic providers keep per-element references for inline and published
  geometry. A snapshot can outlast provider updates and distinct sections
  can select different materials.
- The capture map borrows requests and selections during a stable preparation
  interval. Default slots cover fallback. Worker inputs, cached descriptions
  and draw descriptions can survive that interval. Keep their counted
  selections. Queued scene binding changes retain new slots until RT apply.
  Old publications can survive detach. Scene slot multiplicity, persistent
  viewport demand and cached command invalidation remain independent.

On 2026-12-20 the Win64 Debug Editor all build passed. The 17 threaded
functional targets (`Build/Ownership4Final.xml`) and three inline Vulkan
targets (`Build/Ownership4Inline.xml`) passed. Coverage includes viewport
copy, assignment and destruction, pinned preview demand, stereo slots,
fallback after GC, static and dynamic multi-section snapshots, spline,
instancing, hit proxies, shadow submission, Water, Sandbox and RoadWeaver.
Game and non-Vulkan backends were not run in Stage 4.

Two additional checks failed on both Stage 4 and the unmodified Stage 3
code at `0e12a052e`. No thresholds or viewport expectations were changed.

- The Debug `ViewportTests` run passed 172 of 175 cases. Two display
  resource cases count the startup default black texture and transitions.
  The identity projection test expects the opposite ray to reversed Z.
  The same three cases and values reproduced in `Build/Ownership4ViewportBaseline.xml`
  and `Build/Ownership4.xml`.
- The 32-segment spline actor reconstruction CPU check exceeded its 4 ms
  P95 budget. After the initial Debug run, isolated Release runs measured
  9.6056 ms on Stage 4 and 9.5472 ms on the baseline (20 warmups, 300
  samples). See `Build/Ownership4SplineRelease.xml` and
  `Build/Ownership4SplineBaseline.xml`. These are diagnostic measurements.

### Retirement observations

- `AssetCompilingManagerTests` exercises named replacement with rendering
  stopped. A cancellation callback cannot acquire either configuration.
  The rebuilt object gets a different proxy. The first run exposed a shader
  target lookup before shader startup. Default configuration is now resolved
  only for publication. A live pinned request still needs a selected backend
  because the backend participates in its identity.
- `SceneBindingRequestsTheInheritedPermutation` keeps a child rooted across
  forced parent collection. Its pinned identity survives without the old
  evaluated program. GC marks with `IncludeUnpublished` and repairs by
  reachability before sweep. Private roots were traced through this path.
- `TextureFenceCoversEitherOwnerOrderAndStandaloneRelease` blocks RT while
  both GC orders queue retirement. Default, pinned and twice-retired fixture
  proxies reject later installation and evaluation. The texture finish
  fence covers earlier parameter reads.
- `LastStandaloneReleaseCancelsMaplessDemandOnEitherThread` drops the final
  count on GT and RT with and without initialization. Weak installations
  expire by harness shutdown. The Vulkan drain publishes only one of two
  peers when the first callback drops the other. Live mapless demand still
  publishes on installation and device release waits for the RDG reader.

Win64 Debug Editor validation on 2026-12-20 passed the all build,
16 threaded targets (`Build/Ownership2.xml`) and inline Vulkan material
rendering and static mesh preparation (`Build/Ownership2Inline.xml`).
Game and other backends were not exercised in these stages.

Stage 3 passed Win64 Debug Editor validation on 2026-12-20 with eight
threaded targets (`Build/Ownership3.xml`) and both inline Vulkan targets
(`Build/Ownership3Inline.xml`). The sampler fixture explicitly initializes
default materials for fallback selection. The pixel checks cover readback
after GC. Replay ownership was also checked in source, without forcing
specific GPU completion timing. Game and other backends remain untested.

Further cleanup candidate: only fixtures call the public
`SetMaterial_GameThread` and `SetMaterial_RenderThread` pair directly.
Production uses the update context. Migrate the shared test support before
removing this alternate installation API. Keep late-write coverage on the
production path.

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

- [x] Trace Engine, its plugins, Sandbox and RoadWeaver. Include the proxy
  alias, direct `TRefCountPtr`, `shared_ptr`, raw pointers, lambda captures,
  default slots and standalone fixtures. For each consumer record its
  owner, last read, thread, invalidation point and whether it can outlive
  the owner. Trace proxy, `FMaterial`, Uniform range and RHI ownership separately.
- [x] Trace normal GC, forced reference elimination, same-address object
  replacement, pre-start and stopped queues. Check all direct
  `BeginDestroy` callers. Identify callbacks capable of reacquiring or
  publishing during cancellation. Include a live child of a dying parent.
- [x] Characterize last release on GT and RT with and without initialized
  resources. Include owner release with an outstanding draw, last release
  without an owner command, a mapless request, cancellation during drain
  and repeated release. Distinguish inline RT command execution from
  explicitly deferred deletion. Use temporary traces and existing tests.
- [x] Identify every production consumer of a retired installation.
  Separate test-only assertions about pointer survival from required draw
  output. Record the decisions for Stages 3–5 in Current Status.

Exit with a borrower inventory and reproducible observations of the last
asset read, last proxy use and final destruction. Land new failing cases
with their fixes.

### Stage 1: Use object destruction state for game-thread admission

Depends on Stage 0. Keep the RT boundary unchanged.

- [x] Verify `ObjectLifecycle.cpp` and `DObjectGlobals.cpp` set
  `BeginDestroyed` before calling the material override. Migrate any
  direct test bypass to the real lifecycle.
- [x] Delete `bAcceptingMaterialProxyPublications` and its assignment.
  Use the existing destruction flag at acquisition and publication
  boundaries in `MaterialInterface.cpp` and `MaterialProgramPreparation.cpp`.
  Remove duplicate checks behind `IsValid` in `MaterialUpdateContext.cpp`.
  Preserve the earlier Garbage phase and reachable-owner GC repair.
- [x] Verify cancellation reentrancy, private loading roots, duplicate
  and overwrite behavior, inactive configurations and rejection of late
  proxy acquisition. Do not read UObject flags from the render thread.

Exit with one GT destruction authority and no change in admission timing.

### Stage 2: Make retirement owner-only and simplify final release

Depends on Stage 1. Prioritize `DMaterialInterface::BeginDestroy` and
`MaterialRenderProxy.h/.cpp`.

- [x] Remove public `ReleaseOwner_GameThread` access. Let the material
  owner transfer its default and pinned references to ordered RT cleanup.
  Prefer one command for the owned entries when it preserves ordering and
  avoids extra copies. Migrate standalone tests through real owners or
  existing private test access. Keep explicit termination for borrowed
  asset inputs and cover stopped rendering.
- [x] Close RT admission before dropping parameters. Cancel demand even
  for uninitialized proxies outside the deferred set. Preserve live RHI
  restart, including the RDG reader wait and scene invalidation.
- [x] Trace `Release`, `Retire_RenderThread`, `ReleaseResource` and
  `CancelCacheUniformExpressions`. Remove repeated queue erasure, state
  resets and forwarding where already covered. Keep cancellation before
  deletion for ownerless proxies. Retain the RT handoff if needed to
  remove raw pointers safely. An RT `EnqueueRenderCommand` runs inline.
- [x] Test release of a peer while a drain holds a detached request set,
  queued updates on both sides of retirement, repeated retirement and
  final release on either thread. Preserve the last-use ordering of
  `DTexture::IsReadyForFinishDestroy` for both GC outer orders.

Exit when only the owner ends asset access, temporary reference drops
cannot retire a live owner and final storage deletion uses the existing
RenderCore path. Record any indispensable proxy-specific cleanup.

### Stage 3: Detach the installed material from retired proxies

Depends on Stage 2. Audit `GetMaterialNoFallback`, fallback selection,
post-process bypass, static draw reuse and default materials first.

- [x] In `ResourcePublishesWithoutAProxyAndRetiresInCommandOrder`, replace
  the assumption that a retained retired proxy must return the old program
  with checks on actual consumers. Verify queued reads before retirement,
  rejection of new evaluation and eventual release after the last use.
- [x] Prove that previously prepared draws retain their own material,
  shader map, Uniform range, texture and sampler through recording and
  replay. Distinguish a prepared CPU description from a submitted draw.
  If a consumer still borrows the installation, name it and establish
  its lifetime before clearing `MaterialResource`.
- [x] Reset the retired installation when safe. Verify new mesh selection
  falls back, post-process skips and cached draws cannot select stale
  data. Preserve late-write rejection even with a null resource. Keep
  independent `FMaterial::DeferredDelete` ordering.

Exit with no test-only retention guarantee. Document any required retained
resource and the exact operation that still uses it.

### Stage 4: Remove redundant view and mesh ownership

Depends on Stage 3. Migrate one proven boundary at a time.

- [x] Trace `FViewportClient`, `FSceneViewSettings` and copied view
  families through submission. Remove the custom `shared_ptr` deleter
  wrapping `TRefCountPtr` in production and Vulkan fixtures where lifetime
  permits. Prefer a borrow backed by a named owner or one existing counted
  representation. Preserve incomplete-type support in RenderCore.
- [x] Audit `FStaticMeshBatchCaptureContext::Materials`, batch and element
  proxy fields and `PublishedMaterials` against scene slots and selected
  fallback lifetime. Remove duplicate retention within synchronous
  capture. Keep independent providers and multi-material segments valid.
- [x] Check `FStaticMeshBatchInputs`, `FMeshDrawDescription`, cached
  commands and queued publications across replacement, detach and
  parallel preparation. Remove strong references only where the owner
  demonstrably spans the last read. Preserve slot multiplicity and
  `ActiveBindings` semantics for scene and viewport demand.
- [x] Exercise copied and destroyed viewports, stereo views, pinned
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

# UE Material Render Proxy Ownership Plan

Summary: Make material owners responsible for ending asset access, order proxy deletion and eliminate intrusive proxy ownership.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-21

## Current Status

Planned against Durin `4b5ae5c0d` and local UE 5.8.2 (CL 56702186).
Stages 0–5 complete. The [dispatch cleanup](UEMaterialRenderProxyUpdateDispatch.md#current-status)
established ordered installation and independent Uniform demand.
[Material proxy lifetime Stages 0–3](UEMaterialProxyLifetimeCleanup.md#implementation-stages)
established texture borrow and GC ordering. The independent
[object cleanup](UEObjectPointerAndGCReferenceCleanup.md) owns pointer,
collector and index work.

### Stage 5 remaining scene fixtures on 2026-12-22

The follow-up to `c0620d969` moves material slot reimport, proxy and preview
lifetimes, renderer scene contracts, sky lights and clouds onto the headless
Vulkan fixture. [Scene ownership](../../../Runtime/Rendering/Scene/SceneRepresentation.md#ownership-model)
requires an active RHI at concrete scene construction. Light grid, occlusion
and mesh submission use that device. The reimport and inherited permutation
cases now retire owners without an extra render-thread wait after unregister.

Durin Vulkan advertises ES3_1. The two-layout parameter test retains its
SM5 and ES3_1 checks in `MaterialRuntimeTests` without creating a scene.
GPUScene and viewport recorders supply an RHI. Cooking and shader inventory
can still initialize the renderer module without creating a scene.

Win64 Debug passed 21 targets in `Build/SceneSplit.xml`, six targets in
`SceneSplitInline.xml`, the reimport and layout cases in `SceneSlot.xml`
and `SceneLayouts.xml`, and five isolated material cases in
`SceneIsolated.xml`. Other platforms and backends were not run.

### Stage 5 static mesh test split on 2026-12-22

The follow-up to `f65c26809` supersedes the device-free scene fixture and
extra fences described below. UE 5.8.2 initializes the RHI before rendering
in `Developer/LowLevelTestsRunner/Private/TestCommon/EngineUtilities.cpp`.
`StaticMeshTests` now starts neither subsystem. `StaticMeshSceneVulkanTests`
uses the existing Vulkan fixture for 18 scene, preview and resource cases.
The blocked removal case verifies initialized resources and checks that
the normal mesh release fence delays final destruction.

Position tests check source bytes before upload, real buffer size and reuse,
and CPU storage lifetime. Direct readback would require source-copy usage
on production vertex buffers. Their usage flags remain unchanged.

Win64 Debug passed ten targets in `Build/StaticMeshSplit.xml`, both Vulkan
mesh targets in `StaticMeshSplitInline.xml` and three threaded repeats in
`StaticMeshSplitRepeat1.xml` through `StaticMeshSplitRepeat3.xml`.
`StaticMeshBuildQualificationTests` was build-checked only.

### Stage 5 component discovery on 2026-12-22

The follow-up to `1835251e1` shares mesh and material traversal with the
[component queries](../../../Runtime/Rendering/Materials/MaterialQueries.md#component-queries).
UE 5.8.2 centralizes these lookups in `Private/ObjectCacheContext.cpp`
(lines 619–657 and 958–975). Durin keeps GC and overwrite results scoped
to a single callback. Live-only iterators would skip a garbage-marked
assignment before reconstruction. World code no longer scans components.

Named mesh reconstruction exposed an ordering gap. The former mesh fixture
ran RenderCore without an RHI device. Ordered removal still reads the CPU
mesh, even when no RHI release command is needed. Replacement and destruction
temporarily covered that interval with the mesh fence. A blocked render thread test
checks the old mesh remains allocated and fails destruction readiness until
removal can run. The earlier intermittent iterator failure below is consistent
with this gap, but its original stack was not captured.

Win64 Debug validation used `Build/ComponentDiscovery.xml` (16 targets),
`DiscoveryRepeat1.xml` through `DiscoveryRepeat6.xml` (component cases)
and `DiscoveryInline.xml` (two Vulkan targets). Game and non-Vulkan
backends were not rerun for this private Engine change.

### Stage 5 component ordering on 2026-12-22

The follow-up to `05e7af53d` removes the retirement-time Scene scan,
slot mutation and forced fallback. UE 5.8.2 orders deferred World updates
before GC in `Private/UnrealEngine.cpp:2047–2072`, specifically covering
`SetMaterial` followed by GC. Material assignment dirties render state
in `Private/Components/MeshComponent.cpp:63–112`. Default selection
belongs to construction (`Private/StaticMeshSceneProxy.cpp:2721–2745`).

Durin also eliminates references during marking and supports compatible
named overwrite without GC. A pre-mark update alone misses both paths.
`OnObjectsPendingDestruction` lets the World queue primitive removal
before any owner release in a batch. Surviving components recreate at the
next [publication boundary](../../../Runtime/Rendering/Scene/SceneRepresentation.md#deferred-primitive-recreation).
This avoids creating resources during collection. Named replacement checks
GT assignments, including unpublished and garbage-marked objects. There is
no new reverse registry or global flush.

The component tests cover deferred assignment, loss of an override,
restoration of a mesh default, loss of that default, joint World and
material collection and same-address reconstruction. A direct fixture
must detach even a pending addition before
releasing its scoped material. The Vulkan sampler test removes its primitive
before forcing GC. It verifies previously resolved resources and reads the
old target without reusing a proxy or requiring a new default draw.

Win64 Debug validation on `05e7af53d` plus this follow-up used the Editor
all build, seven additional consumer builds and reports under `Build/`. `BindingOrder.xml` covers 31 targets,
including CoreObject, World, GC, material, scene, Vulkan, Water and Sandbox.
`BindingOrderInline.xml` covers five inline Vulkan targets.
`BindingOrderStartup.xml` covers bounded startup and shutdown.
`BindingOrderCook.xml` generated fresh inputs in `BindingOrderGameReplay`
for `BindingOrderGame.xml`. Non-Vulkan backends were not exercised.

One combined run stopped after joint collection with an MSVC list iterator
assertion in `StaticMeshTests`. The isolated case, whole target, repeated
31-target run and five subsequent `FStaticMeshUpdateTests.*` runs passed
(`BindingOrderRepeat1.xml` through `BindingOrderRepeat5.xml`). The cause
remains unconfirmed.

### Stage 5 scene and mesh retirement on 2026-12-21

In `05e7af53d` the Engine, plugins, tests and Sandbox searches found no
remaining `FMaterialRenderProxyRef`, direct counted proxy pointers,
shared adapters or intrusive proxy methods. Each entry or fixture has
one scoped owner. Scene counts track slot multiplicity and demand only.
RenderCore scheduling and deletion are unchanged. The initial RT fallback
implementation was superseded by component ordering above.

The Editor all build and seven additional consumer builds passed.
`Build/Ownership5Mesh.xml` covers 26 threaded targets. Reports with the
same prefix and suffixes `Editor`, `Inline`, `Startup`, `Cook` and `Game`
cover editor rendering, five inline Vulkan targets, bounded shutdown,
fresh cooking and Game draws. No performance claim is made.

### Stage 5 view submission on 2026-12-21

View settings no longer retain the proxy. The viewport adapter keeps the
material alive and persistent slots drive compilation. The GT resolves
the final material list immediately before enqueue. Renderer uses the
borrowed selection through pass setup and retains prepared resources
for execution. Direct submissions follow the same resolution rule.

Win64 Debug on `fc5e166e9` plus the view changes passed the Editor all
build and 15 threaded targets (`Build/Ownership5ViewFinal.xml`). Coverage
includes compatible overwrite during cancellation and after replacement,
preview copy and assignment, pinned quality, shader reload, camera
blendables, stereo slots, queued rendering before owner retirement and
pixel comparison of stale settings with an empty chain. Four Vulkan
targets also passed with `DURIN_RHI_EXECUTION=inline`
(`Build/Ownership5ViewInline.xml`). The bounded startup and shutdown case
passed (`Build/Ownership5ViewStartup.xml`). Editor Cook and Game draws
passed using the fresh `Build/Ownership5ViewGameReplay` corpus
(`Build/Ownership5ViewCook.xml` and `Build/Ownership5ViewGame.xml`).
Other backends were not run.
The next ownership boundary is scene detach and mesh recapture.

### Stage 5 borrowed getters on 2026-12-21

Both getters now return `FMaterialRenderProxy*`. The owner map moves to
the retirement command. Structural updates and private parameter writes
borrow until earlier RT apply. The rooted default slots clear in queue
order or locally after rendering stops. The default fixture checks every
slot after shutdown. Public GT installation and invalidation can still
target standalone proxies. Those captures became borrows in the scene and mesh step. No change to RenderCore scheduling or cleanup.

Win64 Debug validation on `7111a9b75` plus this Stage 5 change passed.
The Editor all build covers Engine, plugins and Sandbox. RoadWeaver has no
project sources in this checkout. Reports under `Build/` cover:

- `Ownership5Threaded.xml` passed 19 targets including runtime, compilation,
  reload, scene contracts, Water, Sandbox and Vulkan rendering.
- `Ownership5Editor.xml` passed preview and editing, static mesh and Cook.
  `Ownership5Game.xml` passed Game draws from the fresh
  `DURIN_MATERIAL_GAME_CORPUS_DIR=Build/Ownership5GameReplay` corpus.
- `Ownership5Inline.xml` passed material rendering, scene textures and
  static mesh preparation with `DURIN_RHI_EXECUTION=inline`.
  `Ownership5Startup.xml` passed the two-tick normal shutdown case.
- `Ownership5FinalBuild.log` records compile-only coverage of directional
  shadows, GBuffer, material creation and collection, static mesh
  qualification and volumetric clouds. Other backends remain untested.

These results cover the borrowed API migration. Repeat affected gates
after changing view, scene or destruction ordering.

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
| Structural, parameter and invalidation commands | Structural and owner-only parameter updates borrow through RT apply. Fixture owners order their last write before retirement. | No use after deletion. |
| Rooted default material | Per-level borrowed slots publish and clear in order. RT fallback borrows until selection. Shutdown queues the clear before unrooting. | RT clear precedes RT owner release even if GT has unrooted. |
| Mesh components, static, instanced, spline and Water primitives | GT transfers borrowed slots to scene proxies. RT uses them for depth, shadow, batch selection and updates until replacement or detach. Scene reference counts track bindings. | Components detach before release. Surviving components rebuild from current assignments. |
| Preview, viewport and copied view families | GT checks the weak owner and binding ID before borrowing the selected proxy for one command. Persistent slots alone maintain compile demand. | Settings can outlive the asset. Resolved passes must finish before RT retirement. |
| Static and dynamic batches, capture and pass preparation | RT borrows capture keys and values from source batches and default slots, then freezes selected inputs and descriptions for workers. Group keys end with grouping. | Snapshots can persist through recording and outlive a provider update. |
| Raw deferred Uniform set and detached drain | RT checks demand before evaluation. Cancel on owner release, RHI release or final standalone drop. Deferred deletion keeps a canceled peer address valid through the drain. | Yes, briefly. No ownership in the set. |
| Standalone fixtures | Scoped CPU and device owners use the same deletion path. | Texture borrowers must retire before GC. |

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
  queued read, stale binding rejection and weak resource expiration.
  The texture fence test exercises rejected writes before storage cleanup.
- Static batch inputs and frozen descriptions retain the selected material
  and its RT shader map. A CPU description still needs a valid cache during
  Uniform resolution. The resolved range owns the buffer and its resource
  table. Cached commands borrow these bindings through recording. Scene
  invalidation waits for readers and removes commands before device release.
  RHI parameter commands retain shaders and resources through replay
  (`RHICommandList.cpp`, `FSetShaderParametersCommand` and `RetainBindings`).
- `OrderedSamplerChangesPreserveCompatibleDraws` retains actual batch inputs
  and the Uniform range across detach and material GC for 2D and cube textures. It
  checks the old map, texture and sampler, releases those snapshots, reads
  the old target and verifies that the scene no longer has the primitive.
  The post-process test compares a retired slot with an empty slot.

A standalone GT drop hands retirement to RT to cancel uninitialized CPU
requests. Deferred storage cleanup covers the detached drain.

### Stage 5 dependencies and contract constraints

- **Compatible overwrite.** The weak-owner check alone failed after
  reconstruction in `AssetCompilingManagerTests` (initial run in
  `Build/Ownership5ViewFull.xml`). The
  [object system](../../../Runtime/ObjectSystem/GarbageCollection.md#object-registry-and-outer-index) deliberately
  preserves the slot and serial on compatible named overwrite. Comparing
  proxy addresses would also admit allocator reuse. The earlier prohibition
  on adding identity must therefore allow one non-owning view binding ID
  per selected entry. Allocate it only on first use by a view. Resolve it
  against the current owner's small configuration map on GT. This guards
  both submission and removal of old compile demand without changing GC.
- **View submission (resolved).** UE 5.8.2 stores a material interface in
  `BlendableInterface.h`, resolves it in `PostProcessMaterial.cpp` and
  traces pooled MIDs in `SceneViewState.cpp`. Durin restricts object lookup
  to GT. Resolve before enqueue, including direct test submissions. See
  [per-view submission](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#per-view-slot-and-preview).
- **Scene and worker lifetime (resolved).** Providers must expose all
  persistent slots to the scene. Frozen proxy addresses may only be read
  through ordered recording. A texture fence alone cannot protect CPU
  readers. See [static mesh lifetime](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md#lifetime).
- **Destruction and fixtures (resolved).** UE queues deletion from finish
  destruction. Durin transfers entries at begin destruction. Test-only
  late writes run inside a controlled interval before deferred cleanup.
  Future submissions through a saved raw address are invalid.

### View and mesh ownership decisions

- Stage 5 supersedes the Stage 4 aliasing shared pointer. Preview,
  split and stereo settings can outlive their client. The owner key and
  binding ID guard the entry selected at node construction. Renderer never
  resolves objects or holds a counted proxy for these passes.
- `DrawMesh` borrows the request during submission. Only the static list
  entry retains it for future recapture, including recovery after fallback.
  Captured batches carry the selected inputs without the batch-wide request.
  Dynamic providers keep per-element references for inline and published
  geometry. A snapshot can outlast provider updates and distinct sections
  can select different materials.
- The capture map borrows requests and selections during a stable preparation
  interval. Default slots cover fallback. Cached descriptions borrow through
  recording. Only resolved resource owners continue through replay.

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
  A stale view binding cannot resolve the new entry. The first run exposed a shader
  target lookup before shader startup. Default configuration is now resolved
  only for publication. A live pinned request still needs a selected backend
  because the backend participates in its identity.
- `SceneBindingRequestsTheInheritedPermutation` keeps a child rooted across
  forced parent collection. Its pinned identity survives without the old
  evaluated program. GC marks with `IncludeUnpublished` and repairs by
  reachability before sweep. Private roots were traced through this path.
- `TextureFenceCoversEitherOwnerOrder` blocks RT while both GC orders
  queue retirement. Default and pinned proxies reject later installation
  and evaluation before cleanup. The texture finish fence covers earlier
  parameter reads.
- `StandaloneOwnerCancelsMaplessDemandOnEitherThread` destroys the owner
  on GT and RT with and without initialization. Weak installations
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
| Last ordered reader | Owner hands storage to existing deletion machinery after deferred work is detached | Proxy reference counting |
| New draw after retirement | Fall back or skip according to the pass | Test requirement that retired proxies expose the old material, subject to Stage 3 |
| Capture, view and draw | Retain only what outlives its producer | Double ownership adapters and unproven intermediate strong references |

Keep `bOwnerReleased` on the render thread until a replacement is proven
safe for late queued work. Preserve prior Uniform demand across a mapless
drain, per-scene slot counts, active compilation demand and the texture
destruction fence. Reference count alone cannot establish any of these.
Keep default and pinned entries distinct. Introduce no owner token, new
handle hierarchy, reverse registry, GC root or global flush. The one
identity exception is a GT-only ID for entries used by view settings.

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

### Stage 5: Remove intrusive proxy ownership and verify ordered deletion

Depends on Stage 4. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows. Reuse unchanged evidence.

The target is UE-style owner deletion. A counted proxy at a proven
boundary was previously an allowed endpoint. It is now an intermediate
state only. Do not substitute another shared owner, infer last use from a
count, add a global wait or change RenderCore cleanup semantics.

- [x] Return borrows from both material getters. Borrow rooted default
  slots and ordered material update entries. Make exceptional test
  retention explicit across GC and same-address replacement.
- [x] Separate persistent view demand from submitted view lifetime. Remove
  the aliasing shared pointer and preserve pinned and stereo behavior.
- [x] Order scene detach, slot changes, recapture and recording before
  deletion. Remove counted mesh, publication and draw fields.
- [x] Give standalone fixtures scoped ownership. Order deletion after RT
  retirement and the last reader. Remove `FMaterialRenderProxyRef`,
  direct counted proxy types, `ReferenceCount`, `AddRef`, `Release`
  and `GetRefCount`, including test and plugin uses.
- [x] Search all projects for retired APIs and compatibility wrappers.
  Validate material runtime, compile lifecycle, reload, preview, scene
  contracts, affected plugins and project consumers. Build Editor all
  for shared ABI changes that prevent bounded consumer coverage.
- [x] Verify threaded and inline Vulkan with retained old and new draws,
  sampler changes, layout switches, owner release during incremental GC,
  rejected reload, RHI recreation and bounded startup and shutdown.
  Run Game preparation and draws with fresh cooked inputs if runtime
  inputs change. Report untested backends and avoid unmeasured speed claims.
- [x] Update [Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md#renderer-boundary),
  [static mesh publication](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md)
  and affected [texture guidance](../../../Runtime/Assets/Families/TextureSystem.md).
  Record final revision, inputs, reports, deletions and remaining resource owners.

Exit when every asset borrow ends in order, retained draws remain valid
and no proxy reference counting remains.

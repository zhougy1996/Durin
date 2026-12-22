# Persistent View State

Summary: Define optional renderer-owned identity, previous-view metadata, discontinuity, and feature-owned history lifetime for logical view streams.

Modules: RenderCore, Renderer, Engine

Last reviewed: 2026-12-22

## Public Boundary and Ownership

`FSceneViewStateId` is an opaque, process-unique identity. Its default value is
invalid and disables renderer history. IDs are allocated
monotonically and are not reused or inferred from scenes, cameras, textures,
matrices, dimensions, or frame counters.

Each main or auxiliary `FSceneViewport` owns one `FSceneViewStateReference`.
Its idempotent `Allocate` calls `IRendererModule::AllocateViewState`.
Engine defines `FSceneViewStateInterface`. Renderer implements it with
`FRendererViewState`, the game-thread owner of the history token and
[reusable material instances](../Materials/MaterialSceneInputs.md#volume-and-camera-composition).
Use a distinct owner for each concurrent view stream.

Borrow `GetReference()` through `FSceneViewInitOptions::State` only during
game-thread setup. A submitted view carries the history ID and resolved
material proxies. After the last draw is enqueued, `Destroy` or reference
destruction releases the strong MID references and queues history removal.
Switching the default world clears the associated viewport pools immediately,
including on play exit without another frame. Explicit scene views also
check the world key at the start of post processing.

Direct render tests can still request only a move-only history token
from `FRendererModule::CreateViewState` and supply its ID through
`ViewState` with `State` null. This has no MID pool. Invalid, stale or
foreign IDs never create state implicitly. Renderer orders registry
insertion, draws and removal on the render thread. RenderCore holds no
material objects.

Engine shutdown releases viewport owners before the Renderer module is
destroyed. Renderer shutdown flushes queued removals, reports leaked live
states, and destroys any remainder on the rendering thread.

## Render-Thread State

The concrete registry and `FSceneViewState` live in Renderer. Lookup, mutation,
reset, feature history access, and destruction occur only on the rendering
thread. RenderCore contains no previous matrices and no feature resource cache.
Future features extend `FSceneViewState` with strongly typed private members;
they do not add a string-keyed, type-erased public cache.

History age uses `GRenderFrameCounterRenderThread`, not the number of view
submissions. Other viewports, captures, and retries in the same render frame do
not age a view's history. Cloud history rejects a gap above 120 render frames or a backwards counter.

After `FitViewToOutput`, Renderer begins a cloud-local candidate with fitted
projection and view-projection matrices, viewport/output extents,
and scene identity. The history object compares this compatibility
metadata against its last publication. Reconstruction receives only the previous
view-projection matrix and current output size, plus validity, render-frame age,
discontinuities, and the cloud's successful reconstruction sequence.
Resource preparation only reads that sequence; it does not begin a candidate.

## Feature Publication and Reset Rules

`FVolumetricCloudViewHistory` owns its texture and matching camera metadata.
`Begin` does not change published state. Cloud reconstruction publishes both
after successfully recording its commands. Later cloud composition, translucency,
post-process, or presentation failure does not revoke that publication.
The pass calls `Publish` with the completed texture or an explicit null texture
for a spatial-only result. The outer scope calls `Abort` to discard any
unpublished camera metadata. Skipping reconstruction leaves the previous
texture, camera, and sequence intact.

Cloud history rejects first use, explicit camera cuts, scene/output/viewport/
projection/depth changes, inactivity, device/manual invalidation, and interleaved
use. Projection and extent checks remain conservative because the current cloud
algorithm does not define a history-resampling policy. These are cloud
compatibility rules, not a universal validity requirement for future features.

Manual/device invalidation releases cloud GPU history while preserving the
public ID. Explicit cuts and hard-reset signals persist until the feature
publishes a replacement or clear. Disabled consumers publish no candidate; age
and compatibility are rechecked when they next run. Future temporal features
own their own paired resources, metadata, compatibility, and publication point.

## Main-view occlusion history

During `BeginInitViews`, the renderer reserves each persistent view state before
visibility collection and releases it on every exit from family execution.
Interleaved draws run statelessly and leave the active view's HZB untouched.
Cloud publication does not release the reservation. `EndInitViews` begins temporal history
only after resource and draw setup for the view succeeds.

Occlusion history is enabled by default for eligible persistent main views.
The level viewport's **Occlusion Culling** setting is under
**Edit → Editor Preferences → Viewport and Controls → Rendering**. It is saved as
`SceneViewport.OcclusionCulling` in `LevelEditorWorkspace.yaml`.
Disabling it gives the main view frustum-only admission and invalidates its
occlusion history. Render requests can also opt out through
`FSceneViewRenderOptions::bEnableOcclusionHistory`.
The persistent view's `FHZBOcclusionTester` retains the producing frame,
view submission sequence, time, projection and primitive component ID to
test index mapping in each feedback slot. Each visibility range projects
eligible bounds and reads immutable history. A zero stride marks an invalid
projection. An unchanged camera can reuse projected bounds. Identical
projection data can reuse an immutable GPU buffer across batches.
After opaque GBuffer depth is available, the GPU stores the minimum depth per 16×16 tile and tests
each expanded bound against all covered tiles. Each candidate gets one 32-bit
result. The graph records this prefix before independent directional-shadow
passes and requests early dispatch after the readback. Vulkan publishes
completed readbacks at closed submission boundaries as well as frame begin.
Before visibility launch, the render thread copies at most one completed
readback and unlocks it. It never waits for a pending copy. For a moving
camera only the preceding view submission qualifies. A stationary camera
can look past pending copies in the three slots if every intervening view
has the same camera and compatible scene and includes the primitive.
A missing submission, failed copy or invalidation breaks this chain.
Reordering and frustum churn preserve matches by ID. New or returning
members remain visible. Only a confirmed occluded value with valid bounds
can hide a primitive. Shadow caster selection remains independent.

An untrusted depth writer discovered by any range invalidates provisional
culling for the view. Reduction restores the frustum survivors and drops
pending tests. Finalization computes missing relevance for restored primitives
without repeating provider callbacks for primitives already gathered.

Each view has three feedback slots. A slot supports up to 4096×4096 pixels and
4096 tests (16 KiB of readback). Oversized outputs disable history. The
first 4096 eligible candidates in packed order receive tests for the next
submission. A full ring skips production and retains in-flight copies.
Only complete, successful GBuffer draws can enqueue a copy. Missing,
failed or incompatible history leaves each candidate visible. Reuse requires matching
projection, viewport, scene, resource
generation and the scene's occlusion revision. A view ignores previous results after more
than eight seconds idle, a time reset, or a camera step exceeding 45 degrees on
any view axis or 10,000 world units of translation. Smaller camera steps submit
fresh projected bounds. Consumption applies the same thresholds against the
producing view and rejects results older than eight seconds.
Gaps in the global render frame sequence do not
expire the previous render's feedback while the view remains continuous.
Newly exposed objects can still be briefly hidden within those thresholds.
An origin-only rebase also resets history.
An explicit cut takes effect when the view is submitted, even if output validation
rejects the draw.
Switching device generations drops the entire feedback ring.

The scene maintains each primitive's occlusion eligibility and world-space
occlusion bounds. Before HZB testing, the scene evaluates `CanBeOccluded()`
for newly appended primitives in one batch and stores the result in
`PrimitiveFlagsCompact`. Moving an unevaluated entry into the evaluated
prefix restarts the batch at that slot. Material or geometry invalidation
requests a full refresh. The ordinary static mesh proxy checks opaque depth eligibility only for slots
referenced by published LOD sections. Non-main-pass geometry neither
receives tests nor invalidates shared main depth. A potential main depth
writer without a stable depth contract forces frustum admission for the
view and prevents production, even outside the test budget.
The occlusion tester consumes the scene's
primitive identity, eligibility and bounds. It does not capture mesh batches,
geometry records, materials or instance publications.

Scene membership, visibility, transforms and instance updates advance the
occlusion revision when depth coverage may change. Referenced material proxies
and static mesh render data notify attached scenes through the same occlusion
invalidation boundary. This includes program or static property changes,
unknown parameter changes, mesh resource initialization and release, and
published LOD readiness. A write preserves occlusion history when its numeric
value fits the resolved uniform layout and the material is validated opaque
without world-position offset. The write still invalidates the uniform cache.
Bulk parameter replacement and writes that cannot be validated against the
resolved layout invalidate occlusion history conservatively.
An explicit uniform cache refresh does not publish a depth change.
Occlusion invalidation is independent of viewport picking invalidation. Explicit static
mesh instances use the entire primitive's bounds. A partially exposed group
continues to per-instance processing.
Direct draws, CPU merging, GPU compaction and its fallback paths all consume
the same surviving main-view candidates.

## Engine Integration

`FSceneViewport` creates its owner through the active Renderer module, attaches
the ID to Engine-built views, and is retained by the queued render command.
Initialization starts with a cut. World replacement and explicit
`RequestHistoryReset()` calls request another cut; camera possession, teleport,
focus, and cinematic lifecycle owners call that method when they reject
continuity. The request is consumed by the next buildable submission and then
persists inside the feature until a successful history publication.

Owner creation failure leaves the viewport stateless. Resize, output fitting,
and scene changes are also detected from the metadata paired with the last published feature result,
so failed reconstruction cannot advance its camera independently.

## Related Documentation

- [Viewport rendering](../Pipeline/ViewportRendering.md)
- [Render resource lifecycle](../Pipeline/RenderResourceLifecycle.md)
- [Renderer resource recovery](../Pipeline/RendererResourceRecovery.md)
- [Runtime lifecycle](../../Application/RuntimeLifecycle.md)

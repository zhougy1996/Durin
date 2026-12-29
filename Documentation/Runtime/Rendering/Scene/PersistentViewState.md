# Persistent View State

Summary: Define optional per-view ownership, previous-view metadata, discontinuity, and feature-owned history lifetime for logical view streams.

Modules: Renderer, Engine

Last reviewed: 2026-12-30

## Public Boundary and Ownership

Each persistent stream has a move-only `FSceneViewStateReference` on the
game thread. Its idempotent `Allocate` calls `IRendererModule::AllocateViewState`.
The same factory serves main and auxiliary viewports and direct render
fixtures. Renderer implements the Engine interface on `FSceneViewState`.
Use a separate owner per concurrent stream. A null state selects stateless
rendering, including when allocation fails. RenderCore has no view owner.

`FSceneViewInitOptions::State` and `FSceneView::State` borrow the interface
as a raw pointer. Copies do not extend its lifetime. Keep the owner live
until the last enqueue, including extension setup and material resolution.
For synchronous rendering keep it live through the call, or enqueue that
call ahead of destruction on the same ordered queue. Never replay a saved
view or family after retirement. Rebuild it with a live state or leave it
stateless. Pointer equality cannot detect reuse of a freed address.

The game thread owns the [reusable material instances](../Materials/MaterialSceneInputs.md#volume-and-camera-composition).
Changing the default world clears viewport pools even without another
draw. Explicit views check the world key at post-process setup. Resolve
material proxies before enqueue. Release a viewport's owner on the game
thread before handing the last viewport reference to a queued callback.

Scope exit, replacement and explicit destruction call `Destroy`. Renderer
detaches the owner, releases strong material references on the game thread
and queues deletion behind prior draws. Shutdown reports outstanding owners,
detaches them through the same path and drains the queue before unloading.
A late owner destructor therefore has no Renderer callback to invoke.

## Render-Thread State

`GetConcreteViewState` supplies the state directly. A live state from another
renderer cannot supply history. Renderer tracks game-thread owners for shutdown
and render-thread states for bulk invalidation and drain checks. Draws search
neither collection. Queue order covers registration, use and deletion.

Duplicate streams in a family invalidate the layout. Reserve each state before
visibility and hold it through graph completion. An interleaved draw cannot
consume or reset the active history. Scope exit ends the reservation even on
preparation failure and aborts unfinished reconstruction. A missing output
acquires no reservation.

History age uses `GRenderFrameCounterRenderThread`, not the number of view
submissions. Other viewports, captures, and retries in the same render frame do
not age a view's history. Cloud history rejects a gap above 120 render frames or a backwards counter.

After mesh setup the renderer stages a cloud camera for each reserved view
using its fitted matrices, viewport, output extent and scene identity.
History compares those values and the render frame with the last publication.
The view carries the previous view-projection matrix, current output extent,
validity, discontinuities and successful reconstruction sequence into cloud
rendering. The history object alone tracks frame age.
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
projection/depth changes, inactivity, manual invalidation, and interleaved
use. Projection and extent checks remain conservative because the current cloud
algorithm does not define a history-resampling policy. These are cloud
compatibility rules, not a universal validity requirement for future features.

Manual invalidation releases cloud GPU history while preserving the
view state. Explicit cuts and hard-reset signals persist until the feature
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
Each request starts invalid. Its copy may record before GBuffer recording
finishes. After graph execution and successful GPUScene registration, the
render thread publishes only the current request of a successful view with
a complete GBuffer draw. Invalidation or a newer submission prevents late
publication. Discarded copies occupy their slots while in flight.

A later view can map only ready, valid feedback. Missing or invalid view
sequences break the history chain. Reuse requires matching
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
mesh resource initialization and release, and published LOD readiness.
Rejected or unchanged writes leave the uniform snapshot and occlusion
history intact. A changed batch of direct numeric loads preserves history
after opaque depth validation without world-position offset. It still
invalidates the uniform cache. Computed values can overflow even with
finite inputs. Such changes, texture edits and full replacements invalidate
history conservatively.
An explicit uniform cache refresh does not publish a depth change.
Occlusion invalidation is independent of viewport picking invalidation. Explicit static
mesh instances use the entire primitive's bounds. A partially exposed group
continues to per-instance processing.
Direct draws, CPU merging, GPU compaction and its fallback paths all consume
the same surviving main-view candidates.

## Engine Integration

`FSceneViewport` creates its owner through the active Renderer module, attaches
a borrowed interface to Engine-built views, and is retained by the queued render command.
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

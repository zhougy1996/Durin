# Scene Static Mesh Command Publication Plan

Summary: Build dirty static mesh commands through RDG setup tasks and publish validated results once into the existing scene cache.

Last reviewed: 2026-12-16

Status: Active
Completed:

## Current Status

Stages 0 through 2 are complete for P1 of the [UE 5.8 Renderer Architecture roadmap](../Roadmaps/UE58RendererArchitecture.md).
The single producer builds private ranges synchronously and publishes in capture
order. [Mesh Draw Command Resource Ownership](Archive/2026-12/MeshDrawCommandResourceOwnership.md)
moved pass selection into the range and shared pipeline identity into publication.
[ShaderMap Resource Publication](Archive/2026-12/ShaderMapResourcePublication.md) established
first-update publication for complete maps. A visible miss builds only the
affected frame pass and leaves the scene dirty queue alone. Stage 3 is ready.
[Shader Stage 8](UE58ShaderArchitectureAlignment.md#stage-8-qualify-shader-ownership)
passed after [material resource alignment](Archive/2026-12/MaterialResourceArchitectureAlignment.md)
and [PSO alignment](PSOPrecacheArchitectureAlignment.md).
Delay a build across material map publication to test
invalidation and stale result rejection.
Device changes and competing CPU work make elapsed time advisory for P1.
Use ordered work counts, correctness and controlled overlap as acceptance
criteria. No performance threshold was qualified.

## Goal

Remove synchronous per-pass command construction from scene update for eligible
static batches. Publish the same command identities, readiness and retries
through one producer. Expose a dependency that later relevance tasks can consume
without waiting for unrelated work.

[UE Static Mesh Command Selection](UEStaticMeshCommandSelection.md)
owns receiver and caster admission after publication. Preserve its baseline
and parity gates. [Shadow Preparation Optimization](ShadowPreparationOptimization.md)
owns cascade-specific work. [UE Render Thread Mechanism Alignment](UERenderThreadMechanismAlignment.md)
owns recording and backend qualification.

## Selected design

In local UE 5.8.0 CL 53629095, `RendererScene.cpp` schedules
`CacheMeshDrawCommandsTask` after static mesh addition. `PrimitiveSceneInfo.cpp`
partitions command building, and `SceneVisibility.cpp` makes relevance depend
on cache completion. Use those boundaries with Durin's existing
[static batch publication](../Runtime/Rendering/Scene/StaticMeshBatchPublication.md)
and [GPUScene](../Runtime/Rendering/Scene/GPUScene.md) identity rules.

| Boundary | Ownership and result |
| --- | --- |
| Scene update | RenderThread applies removal, transform and addition, updates GPUScene CPU data, refreshes dirty batches and captures stable inputs. Preserve deferred work when resources or configuration are unavailable. |
| RDG setup | Pass the existing family graph through `BeginInitViews`. `FRDGBuilder::AddSetupTask` accepts prerequisites, returns a completion handle and retains unfinished work through graph abandonment. Inline execution honors the same prerequisites. |
| Command build | Partition dirty primitives into disjoint ranges. Workers use private processor contexts and emit complete CPU command data or explicit pending, unsupported or failed outcomes. Keep mutable proxy reads, uniform uploads and thread-affine resource creation on their owner. |
| Publication | One writer validates input identity and installs commands in `FCachedMeshDrawCommandStorage`. Merge in stable pass, primitive, mesh and element order independent of worker completion. Readers see a complete update. |
| First consumer | Carry the cache dependency past independent light and visibility work. Publish before the first dependent read or mutation. Keep the CPU build handle distinct from publication readiness if an owner-thread commit is required. |

The initial consumer may need an explicit join. Place it at the first proven
conflict, never directly after launch. Do not have a worker wait for a queued
RenderThread callback while RenderThread waits for that worker. P4 moves the
dependency into relevance. Keep a single storage instance and a single build
implementation through that change.

## Implementation Stages

### Stage 0: Establish ownership and reference behavior

- [x] Trace `Scene.cpp` from `UpdateAllPrimitiveSceneInfos` through
  `UpdateStaticMeshes`, then `StaticMeshRenderer.cpp` through
  `CacheMeshDrawCommands`, `AddMeshBatch` and the cached draw list context.
  Record every mutable resource, the permitted thread and the first conflicting
  reader, including `Cache.BeginSubmission()`, invalidation and scene teardown.
- [x] Determine which shader bindings and factory operations require the
  immediate list. Specify what can be captured once per shared resource and
  what can run on workers. Resolve the publication thread and completion
  semantics before changing callers. Include no-resource updates in
  `RendererModule.cpp` and `HitProxyRenderer.cpp`.
- [x] Inventory shared API consumers in all `Durin.dworkspace` source and test
  roots. Record the reference revision, settings, load and spread for dirty
  and warm cases. Use timing as context across changes of device and CPU load.
- [x] Record baseline command identities, ordered pass membership, dirty counts,
  pending retries and RT build time for first load, an unchanged family, one
  changed primitive, bulk changes and a shared receiver/cascade fixture.

Exit when the ownership table, consumer inventory and reproducible baseline
identify which work can move and where the first legal publication must occur.

#### Stage 0 ownership findings at `e9e9d22f9`

Today the whole producer runs on RenderThread. Use the existing family graph
created before `BeginInitViews`. Keep publication on RenderThread in P1.
The worker handle means CPU output is available. Signal publication readiness
only after validation, installation and retry bookkeeping.

| Source anchor | Mutable state and selected thread boundary |
| --- | --- |
| [Scene.cpp](../../Engine/Source/Runtime/Renderer/Private/Scene.cpp), `UpdateAllPrimitiveSceneInfos` | RT detaches removals, applies transforms, publishes added static lists and GPUScene CPU data. A validity or determinant-sign change dirties commands. Missing resources or invalid config returns before draining. Generation changes and a global element refresh can requeue the entire scene. RT swaps the dirty vector, clears update indices and refreshes resubmitted batches. |
| [StaticMeshRenderer.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderer.cpp), `ProcessStaticMeshBatch` | RT owns proxy and material capture, factory lookup, material fallback and the attempt scope. Snapshot participation, transforms, persistent IDs, shared list, geometry, declaration, streams and shader references. Workers can validate frozen inputs and compute eligible variants, raster/depth/blend descriptions and command fields in private contexts. Avoid repeated proxy capture per variant. |
| `GetMaterialGroup` and `ProcessStaticMeshBatch` | Keep collection ranges, expression-cache updates, fallback primitive buffers, samplers, section resources, GBuffer pipelines and surface preparation on RT. Resolve shared resources once per applicable key. Pin returned ranges and bindings. Existing cache hits must be resolved on stable storage before handing misses to workers. |
| [MeshVertexFactory.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/MeshVertexFactory.cpp), `Prepare` | The spline branch creates and uploads a mutable uniform through the immediate list. Split this out on RT. Static binding assembly and fragment parameter packing may run on workers only with frozen inputs and task-local outputs. Do not pass an immediate list through the worker build input. |
| [MeshPassProcessor.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/MeshPassProcessor.cpp), `FinalizeCommand` and `Publish` | Replace direct worker publication with ordered private results. RT alone attaches owners, initializes resources, changes relevance slots, entry/free lists, bucket lookup and reference counts. A pending attempt currently requeues the entire dirty span. Preserve that behavior and deduplication on initial migration. |

#### First conflicts and lifetime

1. Ordered publication probes `FindCachedCommand` after private construction.
   Complete an earlier conflicting publication before the next scene mutation.
   The no-resource calls in `RendererModule.cpp` and `HitProxyRenderer.cpp`
   can still detach or replace owners. They must respect this boundary.
2. [PrepareView_RenderThread](../../Engine/Source/Runtime/Renderer/Private/Renderers/SceneRenderPreparation.cpp)
   looks up storage and calls `MeshPreparation.BeginSubmission` before
   visibility. It mutates the description cache. Collection reads the static
   **batch list**. Neither operation needs a newly built command slot.
   Keep storage and lists stable through this interval. Let family light work,
   classification and read-only batch collection overlap private CPU work.
3. Join and commit before the first conflicting resource operation. For the
   normal family path use entry to `EndInitViews` before sky updates and
   `ResolveViewForSubmission` as a conservative common boundary. With
   `DURIN_MESH_DRAW_CACHE=early`, section or GBuffer preparation can read
   `FindStaticCommandInfo` and `GetRetainedBindings` in `SelectStaticPipeline`.
   Both modes check storage generation in `PrepareUniforms_RenderThread`
   and call `FindStaticCommand` and `GetCommand` during group selection.
   `FindCachedCommand` checks for duplicates during ordered publication.
   Waiting until draw recording misses both consumers. Guard earlier nested
   captures or invalidation at their actual entry if they occur.
4. On removal, material refresh, list replacement, generation reset, RHI
   release or teardown, order mutation after outstanding uses or discard
   stale private outputs. Resolve the live owner and compare list, variant,
   bindings, pipeline and generation before writing. Command index, bucket
   and pass can repeat after reuse. Pin resources through the final CPU read.
   Aborted families must drain or discard and requeue still-live dirty work.

#### Workspace impact

The six source/test roots in `Durin.dworkspace` yielded 12 Renderer source
files and 13 Engine test/support files for scene update, cached storage,
command index and init-view symbols. No direct Sandbox or RoadWeaver hits.
Preserve the resource-free call signature. Recheck scene contracts, mesh
processors, GPUScene, material proxy/static updates, static mesh preparation,
directional shadows, cooked water and water zones, including callers through
`SceneTestAccess.h`. The wider `FRDGBuilder` search found 15 RenderCore,
63 Renderer and one Engine source file (`SceneViewExtension.h`), plus 28
test/support files across EngineTests, RenderCoreTests, VulkanRHITests and
shared headers. Recheck RDG and Vulkan consumers if builder layout changes.
Repeat the search at API change time. Local inventories are in
`Build/P1Stage0/{scene,graph}.txt`.

#### Stage 0 observations, 2026-12-15

Reference `e9e9d22f9` plus a temporary probe, Win64-Debug-DurinEditor,
MSVC 14.44.35207, Tracy enabled, default mesh cache and scheduler settings.
Core i5-13400F, 16 logical CPUs, GTX 1060 6GB, Windows driver 32.0.15.8266,
Vulkan 1.4.312, SDK 1.3.296.0. Validation layer state was unverified.
Observed host CPU samples during the three mesh processes ranged from 51–79%,
59–62% and 66–67%, and 38–71% during the shadow process. No exclusive lane.
First use means first scene publication in a process with existing disk caches.

Timed only the RT call to `CacheMeshDrawCommands` after dirty collection.
Each publication appended a row in preallocated memory. File output came
after timing. The values include resource preparation and instrumentation.
They exclude scene mutation, dirty collection, view preparation and GPU work.

| Workload | Dirty | Publications | RT elapsed per run in ms |
| --- | ---: | ---: | --- |
| Hidden 831, initial two LODs | 1 | 14 | 17.392 / 12.690 / 10.768 |
| Enable third LOD | 1 | 21 | 10.375 / 5.907 / 6.064 |
| Restore two LODs | 1 | 14 | 7.193 / 4.752 / 4.086 |
| Hybrid disabled, then restored | 1 per update | 6 then 14 | 3.843 then 6.745 / 2.240 then 4.382 / 2.246 then 4.064 |
| Shadow-only, three LODs | 1 | 3 | 1.231 / 1.219 / 1.337 |
| Add eight hidden proxies 850–857 together | 8 | 168 | 53.138 / 44.593 / 42.037 |
| Nine unchanged proxies, median of 11 updates per run | 0 | 0 | 0.0017 / 0.0013 / 0.0016 |
| Five boxes, first two updates in one process | 5 then 5 | 0 then 35 | 3.460 then 25.882 |
| Five boxes, 300 unchanged updates | 0 | 0 | median 0.0018, nearest-rank p95 0.0026 |

Three runs of `StaticMeshRenderPreparationVulkanTests` passed both
`FStaticMeshRenderPreparationVulkanTests.HiddenStaticMeshPublishesReadyLODsBeforeVisibility`
and `FMaterialParameterCollectionVulkanTests.WorldSnapshotsDriveForwardGBufferAndMaskedShadowValues`.
Extend the 32×32 hidden case after its shadow-only assertion with five repeat
renders, eight more counting proxies sharing geometry and material, a flush,
one bulk render and five repeat renders. The 192×108 procedural collection
case checks output and contributed no static publications.

All three ordered sequences of 240 rows matched, including component, mesh
index, pass, depth compare, color count, command slot and bucket. In each
ordinary LOD the pass-major traversal emitted two Forward variants, one
ShadowDepth and four GBuffer variants. Depth compare values were 1 and 6
for receivers and 1 for shadows. GBuffer used four and five targets.
Compare semantic identity and order across implementations. Slot numbers
are diagnostic because allocation and reuse can change.

`DirectionalShadowBaselineVulkanTests` passed
`FDirectionalShadowBaselineVulkanTests.ProfilesFiveBoxesWithPersistentDrawCommands`
at 1920×1080 with 30 warmup and 120 measured frames per single/three-cascade
configuration. The 35 publications comprised 10 Forward, 5 ShadowDepth and
20 GBuffer commands. Final three-cascade telemetry reported five unique
casters, ten memberships, ten shadow hits and zero misses.

All sampled post-call dirty queue depths were zero. The second five-box
update had five dirty entries, but the samples do not establish its cause.
No positive pending-shader retry was observed. Stage 3 must force a
readiness transition independently of machine cache state.

Local evidence under `Build/P1Stage0/` includes `probe.patch` (removed from
source after sampling), `mesh.log`, `mesh2.log`, `mesh3.log`, `shadow.log`,
`cpu.txt`, GPU JSON files and `data.txt`. Lines 1–312, 650–961 and 962–1273
are mesh runs. Lines 313–649 are the shadow run. D rows record dirty count,
post-call queue depth, publications, nanoseconds and scene size. C rows
record the seven ordered identity fields above. After removing the probe,
rebuilt and reran all three original cases successfully on the same preset.
Clean-source receipts in `Build/.agent-state/logs/` are
`20261215-144215-893961-33344-StaticMeshRenderPreparationVulkanTests.log`
and `20261215-144222-607829-27692-ctest.log`.

### Stage 1: Give RDG ownership of setup work

Depends on Stage 0. Keep raster dispatch outside this API change.

- [x] Add setup task registration and prerequisite handling to RenderCore
  `RDG.h` and builder internals. Use existing Tasks handles. Define graph
  execution, early return, failed setup and destruction behavior for owned data.
- [x] Pass the family graph already created in `SceneRenderPipeline.cpp` to
  the resource-bearing scene update. Keep resource-free scene updates valid
  without creating a dummy graph or draining the pending command queue.
- [x] Test prerequisites with a controlled release, empty work, inline execution,
  completion before registration returns, abandoned graphs and teardown.
  Verify setup cannot mutate graph declarations from a worker.

Exit when a delayed setup can overlap independent owner work, and every graph
exit keeps captured data alive until its last task completes.

#### Stage 1 evidence, 2026-12-15

Tested the Stage 1 source changes on `6e868b706`, Win64-Debug-DurinEditor.
The [setup contract](../Runtime/Rendering/Pipeline/RenderGraph.md#cpu-setup-tasks)
defines both wait points, inline behavior, failure handling and graph ownership.
The [family path](../Runtime/Rendering/Pipeline/RendererFramePreparation.md#ownership-boundary)
uses the original graph. The no-resource regression observed one dirty entry
after two updates and an empty queue after explicit consumption.

All six workspace roots were searched. The only resource-bearing caller was
`BeginInitViews`. The selection analysis included 61 transitive RDG header
consumers. The incremental `all` build passed to check downstream includes
and linkage after the exported scene signature changed
(`20261215-145507-026855-35984-cmake.log`). Bounded execution targeted task
ownership, scene updates and offscreen rendering. The following logs are
under `Build/.agent-state/logs/`.

| Selection | Passed | Receipt |
| --- | ---: | --- |
| RenderContractTests, including seven setup cases | 309 | `20261215-145127-030145-36000-RenderContractTests.log` |
| RendererSceneContractTests | 184 | `20261215-145456-677777-37664-RendererSceneContractTests.log` |
| RendererRDGAllocatorTests | 8 | `20261215-145332-676193-41448-RendererRDGAllocatorTests.log` |
| StaticMeshRenderPreparationVulkanTests, both Stage 0 mesh cases plus `FStaticMeshRenderPreparationVulkanTests.HitProxyIdsRespectDepthBackgroundAndCacheInvalidation` | 3 | `20261215-145410-073816-37360-StaticMeshRenderPreparationVulkanTests.log` |

The controlled test kept Execute work blocked while compile-only inspection
finished. Separate cases covered pipe prerequisites, synchronous completion,
worker declaration rejection, inline failure, failed compilation and abandoned
graph storage. These tests establish dependency ordering. Scene overlap and
timing remain for Stages 3 and 4.

### Stage 2: Separate command building from shared writes

Depends on Stage 1. Change the existing producer in place.

- [x] Replace the borrowed dirty vector and stack capture contexts with owned
  inputs. Pin immutable batch, binding and resource lifetimes. Carry primitive
  identity, static mesh and element identity, pass variant, publication revision
  and resource generation. Never use a packed index alone after slot reuse.
- [x] Split resource preparation from CPU command construction in
  `StaticMeshRenderer.cpp` and `MeshPassProcessor.cpp`. Remove immediate-list
  access from worker entry points. Keep material expression updates, fallback
  primitive uniforms and PSO readiness under the audited owner.
- [x] Reuse registered pass processors with private output contexts. Route
  inline execution through the same range builder and merge. Compare against
  Stage 0 fixtures without keeping a second runtime producer.
- [x] Prove deterministic outputs for reordered range completion, multiple
  materials, mirrored transforms, depth variants and unsupported factories.

Exit when worker construction performs substantive command work, owns no
shared cache writes and matches the reference for eligible inputs.

#### Stage 2 evidence, 2026-12-15

Tested changes based on `1d9d476fb` with Win64-Debug-DurinEditor.
At this checkpoint the render thread prepared material and collection uniforms,
primitive fallback, vertex factory bindings and pipeline readiness.
[Resource ownership Stage 4](Archive/2026-12/MeshDrawCommandResourceOwnership.md#stage-4-make-shader-and-vertex-factory-binding-read-only)
subsequently moved spline uploads to the proxy and factory binding into command construction.
Each `FCachedPassMeshDrawListContextDeferred` retains up to 32 variants for one
pass. Its registered processor builds geometry, shader parameters and command
state without an immediate list. Finalization seals private entries. Only the
ordered merge resolves owners, checks identity, revision and generation, and
writes shared buckets. No second producer remains.

- `RendererSceneContractTests` passed 184 cases, including
  `FPSOPrecacheTests.VertexFactoryRouteEligibilityUsesTheSharedPassFilter`
  for unsupported factory routes.
- `StaticMeshRenderPreparationVulkanTests` passed six cases. In
  `FStaticMeshRenderPreparationVulkanTests`, the feature-level case
  `SceneFeatureLevelMatchesComponentMaterialAndPSOSelection` built two ranges
  in reverse order on a worker, observed empty storage before merge, verified
  the last captured binding and rejected a different device generation.
  `HiddenStaticMeshPublishesReadyLODsBeforeVisibility` checked the Stage 0
  LOD transitions and eight additional proxies with two materials and mirrored
  transforms. It verified pass, depth and target-count variants on every LOD.
  An earlier run returned six commands for both the initial and forward-only
  checks. The fixture now waits for the full capability-dependent count before
  switching settings. Both subsequent runs passed.
  The other cases were `HitProxyIdsRespectDepthBackgroundAndCacheInvalidation`,
  `SplineMirrorsMatchStaticTransformsInPixelsAndNormalMapping`,
  `FMaterialParameterCollectionVulkanTests.WorldSnapshotsDriveForwardGBufferAndMaskedShadowValues`
  and `FMaterialAnimationVulkanTests.MaterialTimeChangesPixelsWithoutReplacingCachedCommands`.
- `DirectionalShadowBaselineVulkanTests` passed the Stage 0 five-box
  qualification case. The `all` build passed. No timing threshold was applied.

### Stage 3: Schedule dirty builds and publish at first use

Depends on [P0 Stage 8](UE58ShaderArchitectureAlignment.md#stage-8-qualify-shader-ownership),
[P0b](Archive/2026-12/MaterialResourceArchitectureAlignment.md),
Stage 2, [resource ownership Stage 5](Archive/2026-12/MeshDrawCommandResourceOwnership.md#stage-5-build-directly-from-dirty-primitive-ranges)
and [ShaderMap Resource Publication](Archive/2026-12/ShaderMapResourcePublication.md).

- [ ] Carry material and scene resource readiness through static mesh addition
  to the cache task. Dispatch dirty primitive ranges before pass selection.
  Verify that scheduling introduces no per-variant capture, scene shader
  requests or writes to shared draw lists during construction.

- [ ] Publish a pending material shader map during a delayed build.
  Verify one coalesced update from the publishing owner, no stale
  installation and no further dirty work after recovery. A complete map
  must work on its first cold lookup without a scene retry.
- [ ] Launch from scene update after batch refresh. Return immediately on an
  empty dirty set. Run independent family work before consuming the result.
  Keep exactly one outstanding publication per scene revision and order
  overlapping families before conflicting updates.
- [ ] Validate revision and resource ownership before installing results.
  Reject stale output after detach, slot reuse, material replacement or device
  invalidation. Preserve newer dirty requests and resource completion
  notifications. Fail closed on invalid input without exposing partial writes.
- [ ] Connect all audited readers and writers to publication readiness.
  Exercise prepare-only, interactive, hit proxy, multiple views, family abort,
  resource recreation and shutdown while work is delayed.
- [ ] Remove the previous synchronous producer loop, migration-only switches
  and redundant capture storage. Verify a disabled scheduler uses the same
  logic and preserves command order.

Exit when a delayed build demonstrably overlaps independent work, a dependent
reader cannot observe incomplete data, and stale work cannot repopulate a
removed command or drop a newer update.

### Stage 4: Qualify the producer and hand off to relevance

Depends on Stage 3.

- [ ] Publish stable section ranges, geometry and factory bindings, supported
  passes, GPUScene capability and instance demand with per-variant command
  indices. Reuse the existing mesh relevance and scene storage. Distinguish
  a nonparticipating pass from a pass requiring a frame build.
- [ ] Demonstrate that material updates, shader replacement, geometry or
  factory changes, removal and device recovery invalidate the affected
  publication before a reader can borrow it. Preserve ordered in-place
  uniform updates when bindings remain compatible. Leave LOD choice,
  pass policy, dynamic inputs and current instance mapping to the view.
- [ ] Verify zero command builds for unchanged eligible primitives after warmup,
  bounded rebuilds for isolated changes, explicit full invalidation, resource
  recovery and identical command membership for inline and threaded runs.
- [ ] Compare receiver and directional shadow output, readiness, fallback and
  draw counts against Stage 0. Check immediate and threaded RHI operation.
  Verify ordering with a task barrier independent of wall-clock thresholds.
- [ ] Measure capture, dispatch, worker build, publication, consumer wait and
  total RT time separately. Report warm overhead and investigate regressions
  under comparable conditions. Gate P1 on correctness and work counts.
  Record any remaining owner-only work and why it requires that thread.
- [ ] Update [scene representation](../Runtime/Rendering/Scene/SceneRepresentation.md),
  [static mesh rendering](../Runtime/Rendering/Scene/StaticMeshRendering.md),
  [frame preparation](../Runtime/Rendering/Pipeline/RendererFramePreparation.md)
  and [RDG](../Runtime/Rendering/Pipeline/RenderGraph.md) where contracts changed.
  Record the publication dependency for P4 and update the roadmap.

Exit when evidence covers the final inputs, the old producer is absent and
the single published cache serves existing consumers without changing their
admission policy.

## Validation and evidence

Use [build selection](../Agents/BuildAndRun.md) and
[test selection and result reuse](../Agents/Testing.md#choose-execution).
Validate RenderCore, Renderer and affected consumers identified in Stage 0.
Include RDG lifetime tests, scene contracts, static mesh and directional shadow
Vulkan fixtures and resource recovery. Expand to an all build if shared header
or ABI impact prevents bounded coverage. Record revision, preset, filters,
results, failures and remaining gates in Current Status.

Follow the [rendering performance baseline](../Development/Build/RenderingPerformanceBaseline.md).
For P1, record device, driver, CPU load, configuration, warmup and workload
with each series. Separate different devices and busy runs. Never transfer an
absolute time threshold between them. Prefer paired Release captures when a
quiet lane is available. Keep raw samples under ignored `Build/` or in CI.
Existing qualification gates in other plans retain their own requirements.

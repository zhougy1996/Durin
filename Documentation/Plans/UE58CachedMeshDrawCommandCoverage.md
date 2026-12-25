# UE 5.8 Cached Mesh Draw Command Coverage Plan

Summary: Extend scene-owned mesh draw commands to stable ISM, spline and picking draws while keeping view selection and instance addressing outside the cache.

Last reviewed: 2026-12-25

Status: Active
Completed:

## Current Status

Stage 0 is ready. The source review covers Durin `4f8d3d6ff` and UE 5.8.0
CL 53629095. No implementation or performance qualification has run under
this plan.

The [pipeline state migration](Archive/2026-12/UE58MeshDrawPipelineState.md#stage-4-architecture-audit)
established packed IDs, direct command storage and per-source ownership.
The subsequent bucket change at `4f8d3d6ff` supersedes that audit's account
of unbucketed merging. The [current grouping contract](../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
requires a valid per-pass bucket. Keep that boundary.

The [frame flow plan](UE58RendererFrameFlow.md#stage-7-verify-the-final-frame-and-close-the-migration)
owns whole-frame scheduling and platform qualification. This plan owns
cache eligibility, publication, selection, invalidation and the resulting
changes in command construction and submission counts. Preserve historical
measurements at their original revisions.

## Goal

**UE 5.8 architectural alignment takes priority over minimizing changes.**
Move stable work to scene publication. Let each view select a command and
provide current instance data. Change shared APIs, tests and contracts
together when they encode the old architecture. Remove superseded paths
once their consumers migrate.

| Owner | Responsibility |
| --- | --- |
| Engine scene proxy | Publish stable LOD and section batches through `DrawStaticElements`. Describe view relevance and provide genuinely dynamic batches when required. Keep Renderer storage types out of Engine. |
| Renderer scene and pass processors | Determine cache eligibility, select shaders, build immutable commands, own per-pass destinations and retire one persistent reference per source. |
| Visibility and mesh pass setup | Select LOD, pass, raster variant and current instance selection. Borrow cached commands or issue explicit build requests. Dynamic builds use the destination pass's local pipeline set. |
| GPUScene and instance culling | Resolve live scene offsets, counts and subsets against the current publication. Produce direct IDs or indirect arguments and preserve native instance ranges. |
| Editor and Renderer picking | Define stable picking identity and its lifetime. Keep request-specific mappings and readback outside persistent draw storage. |

Cache coverage, automatic instancing and native instancing are separate
decisions. A direct cached command can save a build without sharing a bucket.
A single ISM draw can cover many instances with automatic merging disabled.
Never introduce cross-pass local IDs, per-frame full command comparisons,
or a second cache keyed by proxy type or view.

Keep temporary geometry, view-dependent bindings, debug overrides and
unsupported custom providers dynamic. Existing eligible Local static meshes,
including sorted translucency, sky and water, are regression controls.
Native PSO cache redesign, new rendering features and unrelated editor
overlays are outside scope.

## Source comparison

UE locations start at `Engine/Source/Runtime` in the reference checkout.
Durin locations below start at the same relative root. These are review
anchors for the starting revisions. Recheck the relevant implementation
before changing each boundary.

| Area | UE 5.8 reference | Durin starting point |
| --- | --- | --- |
| Eligibility | `Engine/Private/PrimitiveSceneProxy.cpp:159–193` checks a single element, view independence, factory support and external texture constraints. `Renderer/Private/SceneVisibility.cpp:1284–1337,1712` also checks pass and view eligibility. | `Renderer/Private/Scene.cpp:463–485` accepts only primitive addressing. `Renderer/Private/Renderers/SceneVisibility.cpp:324–354` assumes the first row and skips inactive allocations. |
| Relevance | `Engine/Private/StaticMeshSceneProxy.cpp:1397–1577,2438–2492` publishes stable batches and separately decides view relevance. | `SceneVisibility.cpp:431–463,917–930` derives the path from static-list presence for receivers and shadows. `StaticMeshRenderer.cpp:585–608` consumes either gathered batches or uncached static requests. |
| ISM | `Engine/Private/InstancedStaticMesh.cpp:210–214,937,1659,1716–1724` enables caching and scene counts. `Renderer/Private/InstanceCulling/InstanceCullingContext.cpp:1523–1531,1640–1651` reads current counts. | `Engine/Private/Rendering/InstancedStaticMeshSceneProxy.cpp:161–234` publishes no static draws. `SceneRenderPipeline.cpp:225` couples ranges to deferred rendering and automatic instancing. `GPUSceneRendering.cpp:156–195` already resolves dense and sparse data. |
| Spline | `Engine/Public/SplineMeshSceneProxy.h:141`, `Engine/Private/Components/SplineMeshComponent.cpp:189` and `Engine/Private/SplineMeshSceneProxy.cpp:82–108,179–241` reuse static mesh publication and update deformation data. | `MeshVertexFactory.cpp:23` excludes splines. `StaticMeshRenderer.cpp:329,401–414` handles orientation differently in the two build paths. `Engine/Private/Rendering/SplineMeshSceneProxy.cpp:67–119` updates a uniform and clears binding records. |
| Picking | `Renderer/Private/SceneHitProxyRendering.cpp:203–223,851–878,996–999` supports cached passes and resolves batch or primitive identities. | `HitProxyRenderer.cpp:112,272` builds a request map and registers no cache support. `StaticMeshRenderer.cpp:425–437` allocates per-draw ID uniforms. |

Short Durin renderer filenames in this table refer to
`Renderer/Private/Renderers`. Sparse winding selection and the picking map
are Durin design constraints. Verify their semantics independently of UE's
implementation details.

## Implementation Stages

### Stage 0: Establish coverage and resolve migration decisions

Start at the revision in Current Status. Record decisions and evidence here
before implementing dependent stages. Report blockers with the affected
path, observed consequence and proposed resolution as soon as found.

- [ ] Trace one receiver, one directional shadow cascade and one picking
  request from proxy publication through submission. Inventory Engine and
  Sandbox producers, overrides, pass registrations, consumers, tests and
  contracts, including providers that replace persistent rows with dynamic data.
- [ ] Establish a reproducible Release baseline. Separate cold publication,
  warmed views and mutation frames. Count eligible sources, hits, explicit
  bypasses by reason, pending or missing destinations, dynamic builds,
  shader selections, pipeline lookups, bucket reuse, direct and indirect
  submissions, visible instances, retained bytes and transient culling bytes.
  Split by proxy, pass and LOD. Distinguish logical sources from physical draws.
- [ ] Reproduce the 64-row ISM in Forward and deferred modes with automatic
  merging and GPU visibility independently toggled. Include two independent
  proxies, a dense range plus 64 dynamic rows, mirrored and inactive rows,
  masked WPO, a deforming spline, two views, shadows and repeated picking.
  Keep ordinary cached draws and an intentionally dynamic provider as controls.
- [ ] Decide where view eligibility and fallback are selected, how each
  source names a stable winding variant, when the current GPUScene snapshot
  can be read safely, and which mutations require republishing. Compare
  separate sections with unified shadow geometry. Decide how picking IDs
  survive request remapping and how editor-only resources are excluded from game builds.
- [ ] Set workload-specific time and memory regression criteria from repeated
  samples. Record hardware, preset, configuration, warm-up, sample spread,
  counter definitions, source revision and raw evidence locations. Identify
  test expectations that encode obsolete paths.

Exit with a per-path eligibility and invalidation matrix, repeatable
measurements and concrete decisions for the first migration. Keep unresolved
feature-specific issues visible and block only the affected work.

### Stage 1: Separate static publication from view relevance

Depends on Stage 0. Make path selection explicit before publishing new batches.

- [ ] Replace the static-list presence switch with proxy and view relevance.
  Distinguish selecting a cached destination, rebuilding a published batch
  for a view, and gathering new dynamic geometry. Allow different sections
  or passes of one primitive to take different paths.
- [ ] Apply the same decision to receivers, sky capture, directional shadows
  and picking. Preserve the thread restrictions of each provider and the
  ordering of parallel and render-thread collection.
- [ ] Separate an intentional bypass from a missing or stale cached command.
  Preserve publication ownership of pending slots. Never silently rebuild a
  failed publication or emit both cached and dynamic copies of one source.

Exit when mixed-path fixtures show exactly the expected source coverage
per view, pass, LOD and section, including wireframe and shadow overrides.
Existing Local cache hits must survive the change.

### Stage 2: Separate cached commands from live instance selection

Depends on Stage 1. Establish one addressing contract for both build paths.

- [ ] Replace the primitive-only cache gate with pass, batch, factory,
  resource lifetime and view-independence checks. Enable each addressing
  mode only when its consumer can resolve it. Preserve the one-command
  per published destination invariant.
- [ ] Keep stable addressing intent in published metadata. Resolve scene
  offsets, current counts, row IDs and immutable run snapshots at the
  appropriate view or submission boundary. Reuse the GPUScene resolver.
  Distinguish persistent rows from submission-owned dynamic allocations.
- [ ] Cover dense-to-sparse transitions, zero active instances, relocation,
  stale packets, cancellation and parallel recording. Pin selected data
  through the last reader. Keep bucket identity independent of current
  instance addresses and preserve original geometry offsets.

Exit when a cached fixture survives count and allocation changes without
reading stale rows or rebuilding stable commands. Direct and indirect paths
must produce the same selected instance IDs and preserve required order.

### Stage 3: Decouple native instance ranges from automatic merging

Depends on Stage 2. Establish range behavior before switching ISM ownership.

- [ ] Remove the dependency of native range selection on
  `bEnableDynamicInstancing`. Select range support by geometry, material,
  pass and available instance transport. Cover Forward and deferred receivers
  and the corresponding shadow paths.
- [ ] Use ordered direct IDs when GPU visibility is disabled or unavailable.
  Preserve GPU visibility where supported. Verify direct fallback for budget
  exhaustion, missing compute support and sparse subsets.
- [ ] Keep incompatible instance streams, per-row material or ordering
  requirements and view-dependent selection on explicit fallback paths.
  Preserve the valid-bucket rule for automatic merging.

Exit when the eligible single-section, single-winding 64-row fixture uses
one native range per applicable pass with merging on or off. Verify all
64 rows, two independent views and the separate unbucketed control.

### Stage 4: Cache instanced static mesh commands

Depends on Stages 1–3. Land dense support before sparse and mixed winding.

- [ ] Reuse static mesh LOD and section publication for ISM. Publish stable
  geometry, material and factory bindings for receiver and shadow commands.
  Fetch dense counts from the current primitive. Verify empty, growing,
  shrinking and relocated allocations without republishing unchanged state.
- [ ] Extend selection to sparse runs and both winding signs. Derive raster
  state from the selected winding, including mirrored parents. Select only
  nonempty variants and exclude inactive rows. Avoid multiplying commands
  by instance count or retaining the previous frame's run pages.
- [ ] Validate transform and custom-data patches, material changes, LOD
  streaming, proxy replacement, visibility changes and shadow-only geometry.
  Retire obsolete variants after readers finish. Preserve masked and WPO
  behavior and ordered fallback for unsupported sections.

Exit when warmed eligible ISM views and cascades perform zero dynamic
command builds for covered sources. Demonstrate bounded storage by LOD,
section, pass and required raster variants. Verify image, depth, shadow,
instance selection and logical draw feedback against the reference path.

### Stage 5: Cache spline mesh commands and narrow invalidation

Depends on Stages 1–2 and the shared publication work in Stage 4. Spline
work can proceed while sparse ISM selection is being qualified.

- [ ] Share static LOD and section enumeration while retaining spline
  geometry bindings. Enable factory caching only for stable resources.
  Use the same orientation and culling decision for cached and dynamic builds.
- [ ] Update deformation parameters, bounds and GPUScene data coherently.
  Keep stable bindings alive across ordinary deformation. Invalidate affected
  commands on binding replacement or a raster-state transition, including
  sign changes, zero scale and orientation changes along the spline.
- [ ] Exercise receiver, shadow, material reload, LOD changes, delayed
  recording and removal. Preserve dynamic fallback for unsupported overrides.

Exit when repeated deformation with unchanged bindings and raster state
causes no command rebuild. Verify transitions against the dynamic reference
for culling, winding, bounds, silhouettes and shadows.

### Stage 6: Cache eligible editor hit-proxy commands

Depends on Stages 1–2 and the Stage 0 identity decision. Validate migrated
ISM and spline selection after Stages 4–5.

- [ ] Give stable primitive or batch identity an explicit owner and retirement
  point. Resolve request-local IDs without retaining transient uniform ranges
  or stale editor objects in a scene command.
- [ ] Enable cached picking for eligible static geometry. Preserve selection
  filters, masked surfaces, instance identity where supported, request-specific
  overrides, material-dependent refresh and genuinely dynamic overlays.
- [ ] Test repeated picks, changed mappings, ID reuse, hidden and removed
  primitives, multiple views and scene teardown. Check editor and game
  consumers when shared declarations or build dependencies change.

Exit when repeated eligible picks reuse commands and return the expected
current IDs. A stale request must never select a replacement object.

### Stage 7: Audit UE alignment and qualify the migration

Depends on Stages 1–6. Compare the final revision with the UE references
and Stage 0 matrix.

- [ ] Trace each migrated and retained dynamic path. Record source locations,
  ownership, fallback reasons, invalidation triggers and evidence for each
  remaining UE difference. Remove duplicate builders, obsolete routing flags
  and temporary probes. Preserve an independent correctness reference in tests.
- [ ] Repeat matched workloads. Require zero warm dynamic builds for eligible
  sources, correct cache retirement, stable storage under equal-peak churn,
  exact source and instance coverage, expected submission counts and visual
  parity. Investigate threshold violations and document their disposition.
  Report CPU costs separately from GPU timings and memory.
- [ ] Reconcile the owning runtime and editor contracts as each change lands.
  Close this plan only after recording final test results, measurements,
  accepted differences and any follow-up ownership in Current Status.

## Validation and handoff

Follow the [build workflow](../Agents/BuildAndRun.md),
[test selection and reuse policy](../Agents/Testing.md#choose-execution)
and [documentation workflow](../Agents/Documentation.md). Select affected
targets at each stage. Preserve passing evidence for unchanged inputs.

| Risk | Starting coverage |
| --- | --- |
| Relevance, cache lookup, stale work, ownership and bucket boundaries | `RendererSceneContractTests`, `RendererSceneVulkanTests` |
| Static preparation, LOD, spline state, shader invalidation and picking | `StaticMeshRenderPreparationVulkanTests`, `MaterialShaderReloadTests` and affected editor picking consumers |
| Native ranges, dynamic rows, visibility and material data | `GPUSceneVulkanTests`, `MaterialRenderingVulkanTests`, especially `StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping` |
| Cascades, raster variants and independent passes | `DirectionalShadowBaselineVulkanTests` and affected GBuffer, water and editor regression targets |

Adjust tests that assume dynamic construction, fixed old draw counts or
an exclusive relevance path. Retain checks for pixels, IDs, ordering,
resource lifetime and failure handling. Keep raw samples under the ignored
`Build/` tree or in CI artifacts. Update the [publication contract](../Runtime/Rendering/Scene/StaticMeshBatchPublication.md#static-command-relevance),
[instance contract](../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
and [frame contract](../Runtime/Rendering/Pipeline/RendererFramePreparation.md#required-recording-and-invalidation-contracts)
with their implementations.

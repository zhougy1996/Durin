# ShaderMap Resource Publication Plan

Summary: Publish usable material shaders with their map and remove scene-owned shader requests before scheduling static command builds.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stage 0 is complete. [The audit](#stage-0-findings-at-61c7c8656) records
the retained guarantees from [mesh command resource ownership](MeshDrawCommandResourceOwnership.md).
Stage 1 is complete. [Validation](#stage-1-validation) covers generated
content, selection and lifecycle. Stage 2 is complete.
[Validation](#stage-2-validation) covers concurrent RHI publication and
release within one session. Stage 3 is complete. [Validation](#stage-3-validation) covers fixed
stage completion, direct pass selection and cooked replay.
[Stage 4](#stage-4-findings) verified first-update publication and removed
visible-miss retries. The synchronous producer is ready for [P1 Stage 3](../../SceneStaticMeshCommandPublication.md#stage-3-schedule-dirty-builds-and-publish-at-first-use)
in the [UE 5.8 roadmap](../../../Roadmaps/UE58RendererArchitecture.md).

## Goal

A complete material map provides typed shaders for every admitted factory
and permutation on first use. Material publication owns compiler results,
resource initialization and replacement. The shader resource owns device
objects. Recording may outlive dispatch. Keep one production lookup path,
migrate callers with each changed contract and remove superseded machinery
in the same stage. No compatibility mode or scene-side warmup pass.

UE 5.8 reference points under `Engine/Source/Runtime` are
`RenderCore/Private/ShaderMap.cpp` (`FinalizeContent`),
`Engine/Private/Materials/MaterialShared.cpp` (`TryGetShaders`),
`RenderCore/Public/Shader.h` (`FShaderMapResource::GetShader`) and
`RenderCore/Private/ShaderResource.cpp` (`CreateShaderOrCrash`).
UE can publish incomplete maps and request compilation. Distinguish an
unavailable permutation from a complete map with a cold device resource.

## Implementation Stages

### Stage 0: Audit shader publication contracts and retire obsolete test guarantees

- [x] Trace generated, fixed and cooked shader publication, first use,
  replacement and device release against UE 5.8. Identify consumer boundaries.
- [x] Replace tests tied to temporary ownership, eager allocation or retry
  mechanics with observable selection, compatibility and lifetime checks.
  Keep headless validation independent of a device.
- [x] Validate changed tests and assign cold-start and pending coverage to
  the owner of the new contract. Update the roadmap and P1 handoff.

#### Stage 0 findings at `61c7c8656`

- [Compilation](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialShaderCompilation.cpp#L212)
  validates and stores code. [Cooked loading](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialCookedProgram.cpp#L345)
  decodes independently. Both must finalize content before sharing it.
  Cache hits should reuse that content. Proxy replacement already invalidates
  static draws and uniform bindings in
  [SetShaderMap_RenderThread](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialRenderProxy.cpp#L316).
- [Runtime assembly](../../../../Engine/Source/Runtime/Engine/Private/Shader/MaterialShader.cpp#L383)
  currently constructs a map per selected combination. RenderCore's
  [type index](../../../../Engine/Source/Runtime/RenderCore/Private/Shader/ShaderMap.cpp#L339)
  alone cannot distinguish multiple permutations of one type. Preserve
  per-stage selection and validate layouts across the selected stages only.
- Cached commands copy ready slots and [collect misses](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderer.cpp#L535).
  Even immediate success schedules another update. Dynamic selection
  and post processing request slots directly. Hit proxies and PSO collection
  use `PrepareShaders`. Migrate all these consumers. A true fixed-stage
  [pending result](../../../../Engine/Source/Runtime/Engine/Private/Shader/ShaderMapPreparation.cpp#L196)
  needs a live owner through completion. Keep the generic slot tests for
  cancellation, shared work and generation changes. They impose no scene retry.
- [Device release](../../../../Engine/Source/Runtime/Renderer/Private/Resources/RendererResources.cpp#L81)
  drains execution and clears runtime slots. Stage 2 must preserve that
  ordering when moving ownership. The existing per-resource mutex does
  not establish safe teardown or backend access on arbitrary threads.

[Shader contract tests](../../../../Engine/Tests/Native/RenderCoreTests/Private/ShaderFoundationTests.cpp#L589)
now distinguish two permutations in one immutable input by reflection,
reject a missing third and read both after releasing input and selection
handles. Headless inspection never requests an RHI object.
[Repeated Vulkan lookup](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L6690)
checks native shader identity and reusable bindings independently of wrapper
allocation. Keep rejection of invalid program, entry point and factory,
and the RenderThread ban on synchronous compilation. The existing hidden
LOD fixture waits for convergence. Stage 4 must also test the first update
without a waiting loop. P1 retains the delayed invalidation gate.

Validation over `61c7c8656` with the Stage 0 fixture edits passed all 89
`RenderShaderContractTests` cases on Win64 Debug Editor. In
`StaticMeshRenderPreparationVulkanTests`, both
`HiddenStaticMeshPublishesReadyLODsBeforeVisibility` and
`SceneFeatureLevelMatchesComponentMaterialAndPSOSelection` passed with
threaded and inline RHI on a GTX 1060 6GB (Vulkan 1.4.312). CPU load was
uncontrolled. No timing threshold was applied.

### Stage 1: Finalize shader content with the material map

- [x] Build immutable typed content at material finalization for compiled,
  cached and cooked maps. Index by type, factory and permutation. Validate
  accepted bindings and targets before publication. Keep failed replacements
  from displacing valid content.
- [x] Make selected stages reference that content. Remove reconstruction
  of generated shader objects from per-pass bytecode. Support headless
  cooking and shared vertex stages across passes.
- [x] Verify first lookup, multiple permutations of one type, partial maps,
  reload, cache hits and cooked round trips. Check material compiler,
  shader contracts and cook integration.

#### Stage 1 implementation

[Material finalization](../../../../Engine/Source/Runtime/Engine/Private/Shader/MaterialShader.cpp#L321)
uses the same typed content for compiler results and validated cooked
input. Registration rejects unfinalized candidates. Selected stages retain
the immutable content independently of the program cache key. The pass
merges only the selected stages' layout. It never rebuilds generated shader
objects from combined bytecode.

UE 5.8 searches ordered factory maps and then a type and permutation hash
in `FShaderMapContent::GetShader`. Durin uses one index keyed by registered
type, permutation and factory, with a null factory for shared stages.
The [shader resource index](../../../../Engine/Source/Runtime/RenderCore/Private/Shader/Shader.cpp#L149)
selects the matching device stage without another type lookup.

[Engine exit](../../../../Engine/Source/Runtime/Launch/Private/EngineLoop.cpp#L477)
stops producers and drains rendering before RHI exit. The supported
lifetime is one RHI session. Renderer resource invalidation during that
session is distinct from replacing the device. Release native references
before backend destruction. Reusing an installed map after a second RHI
initialization in the same process is outside this plan. Repeated test
initialization checks test isolation only.
At the end of Stage 1 the remaining work comprised fixed stage requests,
eager RHI pointers and scene retries.

#### Stage 1 validation

Win64 Debug changes over `e6c89e115` passed the Editor all build and
89 shader contracts. The [typed reference test](../../../../Engine/Tests/Native/RenderCoreTests/Private/ShaderFoundationTests.cpp#L589)
checks distinct permutations, missing entries, shared vertex identity
across passes and retained content. A failed copy cannot displace the
registered map. The material compiler (134), lifecycle (40), reload (1)
and shader cook integration (1) tests passed. These headless results
remain applicable after the final renderer invalidation and native
resource shutdown edits. No shader selection or content changed afterward.

The final build passed 184 scene contracts, the Stage 0 Vulkan pair within
the broader static selection (18 threaded and 12 inline), two PSO cases,
two renderer reload cases and two directional shadow qualifications.
Win64 Debug Game replayed eight cooked draws from the resource ownership
Stage 3 corpus. The GPU was a GTX 1060 6GB with Vulkan 1.4.312. CPU load
was uncontrolled. No timing threshold was applied.

One threaded run stopped after adapter enumeration during the eighth
initialization of the diagnostics fixture. The log contained no failing
assertion and no matching application fault was found. The identical
18-case selection passed on both subsequent runs. The cause remains
unknown. This fixture does not carry a material map between devices.

### Stage 2: Give shader resources ownership of device creation and release

- [x] Audit backend thread access, resource locks and device teardown.
  Provide synchronized lazy access with one published RHI identity per
  stage and device. Avoid holding shared registry locks across creation.
  Keep command binding free of compilation and reflection.
- [x] Retain map resources through setup, recording and submission. Order
  device release against in-flight access. Retire eager pointer arrays
  and creation flags once consumers use the resource.
- [x] Race cold reads, delay recording across replacement, invalidate resources
  on the active device and verify release before backend destruction. Cover
  supported RHI execution modes and run an all build for shared RenderCore
  or RHI ABI changes.

#### Stage 2 implementation

UE 5.8 reads an atomic slot in `RenderCore/Public/Shader.h` and creates
outside the publication lock in `RenderCore/Private/ShaderResource.cpp`.
Durin uses [an atomic slot per resource index](../../../../Engine/Source/Runtime/RenderCore/Public/Shader/Shader.h#L616).
A cold race can create several native candidates. Compare-exchange publishes
one reference. Losing candidates use normal RHI deferred deletion.
[Cooked identity sharing](../../../../Engine/Source/Runtime/RenderCore/Private/Shader/ShaderData.cpp#L148)
holds its registry mutex only for lookup and insertion. Vulkan uses local
module creation data and atomic diagnostic counters. Metal uses a local
autorelease pool and library creation state. Metal review was source-only.

[Mesh pass selection](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/MeshPassProcessor.cpp#L629)
retains typed content. Both PSO paths obtain the device stages at pipeline
construction. Vertex factories only prepare bindings. Material stage
selection has no device creation flag, device pointer array or device
failure retry contract. Existing fixed stage readiness remains in Stage 3.

The recording owner retains the map while accessing a borrowed shader.
Recorded work retains RHI references independently. Renderer shutdown
drains recording and submission before global map shutdown releases
live slots. Cooked stage references retire at RHI resource release.
The contract excludes lookup racing terminal release and any in-process
device restart.

#### Stage 2 validation

Win64 Debug changes over `5efbafda5` passed the Editor all build and 184
scene contracts. The [mesh pass test](../../../../Engine/Tests/Native/EngineTests/Private/GPUSceneTests.cpp#L332)
counts zero device creations during selection, two on pipeline construction
and no additional creations on reuse. Invalid material input still fails
during selection.

The [cold race](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L6304)
gates eight recorders until map replacement, then checks shared identity,
command replay and the loss of the live map's reference at shutdown.
Vulkan static selections passed in threaded (18) and inline (13) modes.
Both include the race and exclude repeated device initialization.
Two renderer reload cases, two PSO cases and two directional shadow
qualifications passed on a GTX 1060 6GB with Vulkan 1.4.312. CPU load
was uncontrolled. Timing was informational.

Win64 Debug Game replayed eight cooked draws from the resource ownership
Stage 3 corpus. The shared vertex stage retained one device identity
across materials with different fragment stages. Editor suites passed
89 shader contracts, 134 material compiler tests, 40 lifecycle tests,
one shader cook integration case and one material reload case.

### Stage 3: Unify fixed shader readiness and pass selection

- [x] Give fixed stages a publishing owner. Cover independent vertex
  factories, built-in materials, opaque shadows and cooked requests.
  Route genuine pending compilation through resource completion and normal
  material invalidation, including hidden primitives. Preserve diagnostics,
  cancellation and failure suppression.
- [x] Use the same typed selection for PSO precache, dynamic draws,
  hit proxies, post processing and cached commands. Preserve validated
  cross-stage layout merging without a second owning shader map.
- [x] Verify precache identity, unsupported permutations, masked and
  opaque shadows, fallback, reload and independent geometry. Force a
  pending dependency to complete and prove idle frames do no polling.

#### Stage 3 implementation

UE 5.8 `FMaterial::TryGetShaders` in `Engine/Private/Materials/MaterialShared.cpp`
selects the installed shader map for the calling thread. Durin callers
already retain that publication. [TryGetShaders](../../../../Engine/Source/Runtime/Engine/Private/Shader/MaterialShader.cpp#L512)
uses type, factory and permutation without a renderer generation. The result
owns references to the selected content and its merged layout. This removes
the second mesh shader map, pass compatibility strings and hashes, and the
synchronous material selection API.

Durin's independent vertex factories and built-in materials can use
[fixed stages](../../../../Engine/Source/Runtime/Engine/Private/Shader/MaterialShader.cpp#L360)
outside a generated program. Their resource owns the pending job or cooked
output and publishes bindings once. An accepted map supplies its generated
opaque or masked shadow fragment. Missing generated entries fail lookup.
A completed fixed stage schedules the normal [material invalidation](../../../../Engine/Source/Runtime/Renderer/Private/Scene.cpp#L524)
for subscribed proxies. Global shader shutdown retires these resources
before the module containing their shader factories can unload.

Unifying [static lookup](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderer.cpp#L627)
required retiring the Stage 4 query slots, sweeps, list copies, missing
lists and primitive retries in this change. Ordered publication still
checks the scene generation, primitive revision and binding. Stage 4
retains the independent visible cache miss audit and the P1 handoff.

#### Stage 3 validation

Win64 Debug changes over `fa8f8f4ec` passed the Editor all build, 90
shader contracts, 134 material compiler tests, 40 lifecycle tests, a
material reload case and 184 scene contracts. The [controlled completion
test](../../Engine/Tests/Native/RenderCoreTests/Private/ShaderFoundationTests.cpp#L1721)
holds a fixed job pending across two lookups. The subscribed scene sees
one invalidation on success, none while idle and none for stale, failed
or canceled work. The previous selection remains usable after replacement.

The [hidden LOD case](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L6091)
uses independently compiled materials with component precache disabled.
The two ready LODs supplied 14 commands with no dirty work left for the
next update. The Vulkan selections covered 18 threaded and 13 inline
cases, including independent geometry, hit proxies, post processing,
fallback and shadows. Two renderer reloads, GBuffer invalidation, two
PSO cases and two directional shadow qualifications passed.

The shader cook integration case checked built-in Forward, GBuffer and
opaque shadow combinations after ShaderBuild shutdown. The Game inventory
now includes `Surface.Forward` and `Surface.GBuffer`. The material cook
export regenerated `Build/ShaderMapStage3Replay` for eight Win64 Debug Game
draw cases. The device was a GTX 1060 6GB with Vulkan 1.4.312. Timing
was advisory. Metal execution was unavailable.

### Stage 4: Remove scene shader requests and return scheduling to P1

- [x] Remove remaining query slots, weak program sweeps, published shader
  list copies, missing lists, request merging and shader-driven primitive
  retries. Audit visible cache misses independently. Keep ordinary dirty
  updates for registration, material changes and renderer invalidation.
- [x] Prove a complete cold map builds all eligible hidden LODs in one
  scene update without precache or a visible draw. Check no extra dirty
  work on the next update, reverse completion and stale result rejection.
- [x] Repeat P1 scene, static and shadow coverage, material updates, cooked
  Game replay and renderer resource invalidation. Update durable rendering contracts and
  return the producer to P1 without changing its scheduling here.

#### Stage 4 findings

The Stage 3 producer already had no scene shader requests or pending
primitive retries. The remaining write was a solid view miss queuing its
owner even when an unchanged scene would publish the same variants again.
UE 5.8 `SceneVisibility.cpp`, `FDrawCommandRelevancePacket::AddCommandsForMesh`,
never queues scene work here. UE skips an absent cached slot and requests
dynamic builds for uncached meshes. Durin can select view-specific variants
outside its persistent set. It uses the existing frame draw list for each
unselected pass. Both lookup modes now validate the same static slot.
Only scene and primitive code can request a static update.

On `2d61d2248` plus this change, the [cold hidden case](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L6091)
inspected a single family before any warmup retry. With component precache
disabled, two hidden LODs supplied 14 commands in one submission and left
the dirty queue empty. Reverse completion and rejection after generation,
revision and detach changes still passed. The [visible case](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L6980)
evicted commands without invalidation. Two successive frames produced the
expected pixels with misses, zero hits, empty storage and no queued update.
Explicit invalidation restored hits.

Win64 Debug passed 184 scene contracts, 18 threaded and 13 inline Vulkan
cases including material updates, two resource reloads, GBuffer invalidation,
two PSO cases and two directional shadow qualifications. Threaded
`DURIN_MESH_DRAW_CACHE=early` also passed the hidden, visible and feature
level cases. Game passed eight cooked draws using a hash-verified copy of
the Stage 3 corpus at `Build/ShaderMapStage4Replay`. The GTX 1060 6GB ran
Vulkan 1.4.312. Timing was advisory. Metal was unavailable.

## Validation

Follow [build selection](../../../Agents/BuildAndRun.md) and
[test selection](../../../Agents/Testing.md). Record the tested revision, cases,
configuration and device where relevant. Gate on resource identity, work
counts, ordered publication and rendered output. Treat timing as advisory
under variable CPU load and device changes.

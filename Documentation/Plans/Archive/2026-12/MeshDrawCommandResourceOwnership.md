# Mesh Draw Command Resource Ownership Plan

Summary: Publish material and scene resources before mesh processing and build cached draws from read-only primitive ranges.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stages 0 through 5 are complete. The Editor build, resource contracts,
worker lifetime checks and Vulkan draws passed. See the [final evidence](#stage-5-implementation-and-evidence).
This work follows [P1 Stage 2](../../SceneStaticMeshCommandPublication.md#stage-2-separate-command-building-from-shared-writes)
in the [UE 5.8 roadmap](../../../Roadmaps/UE58RendererArchitecture.md).
P1 Stage 3 now owns scheduling and publication waits.

## Goal

Move writes to the lifetime of the object that owns each resource. Dispatch
from dirty primitives without enumerating command variants on RenderThread.
Keep one implementation for inline and scheduled work. Migrate all consumers
of a changed contract together and remove the superseded path in that stage.

## Stage 0 findings and decisions

Local UE 5.8.0 CL 53629095, relative to `Engine/Source/Runtime`:

- `Engine/Private/Materials/MaterialRenderProxy.cpp` lines 606–626, 651–676,
  817–838 and 906–959 show compatible updates, deduplicated requests,
  cancellation on release and deferred completion. `Renderer/Private/RendererScene.cpp`
  lines 5475, 6396–6413 and 6545–6550 order expression updates, static mesh
  addition and command caching. The middle task can record resource commands.
- `Renderer/Private/ShaderBaseClasses.cpp` lines 127–142 and 347–385 bind the
  material cache and resolve collection IDs against the scene, then defaults.
  `RendererScene.cpp` line 778 orders map replacement after asynchronous readers.
- `Renderer/Private/PrimitiveSceneInfo.cpp` lines 592–661 and 734–760 partition
  primitives before pass processing and finalize private results in range order.

| Durin boundary | Ownership decision and cleanup |
| --- | --- |
| [Collection binding](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/SurfaceMaterial.cpp#L260) | A Scene publishes instance buffers. Collection defaults belong to the collection resource lifecycle. Retain ordered collection IDs and layout requirements in material metadata. Use the existing direct range binding for every collection. Remove nested collection members, table comparisons and per-material default buffer maps. |
| [Material update](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialRenderTypes.cpp#L6) | A proxy owns logical material identity. Compatible updates preserve that identity. Draws observe values according to ordered updates and draws. Retain physical resources through their actual consumers. |
| [Resource table](../../../../Engine/Source/Runtime/RHI/Private/RHIBufferUpdates.cpp#L183) | CPU table replacement precedes queued content upload. [Parameter recording](../../../../Engine/Source/Runtime/RHI/Private/RHICommandList.cpp#L84) reads members during canonicalization. [Vulkan](../../../../Engine/Source/Runtime/VulkanRHI/Private/VulkanUniformBuffer.cpp#L32) replaces allocations on execution. Order these separate observations and retain referenced resources through their last use. A strong reference alone cannot freeze contents. |
| [Proxy invalidation](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialRenderProxy.cpp#L371) | The proxy requests refresh or recreation. RenderThread drains requests before static addition and dynamic use. Remove lazy updates in both [static and view preparation](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderer.cpp#L528). Keep Renderer resource resolution behind the existing module boundary. |
| [Shader selection](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/MeshPassProcessor.cpp#L696) | Shader publication owns RHI creation. Workers query published permutations and construct minimal pipeline descriptions. Keep backend PSO creation and precaching in their existing systems. |
| [Deferred context](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderer.cpp#L416) | Retain shared immutable inputs once per owner or range. Remove per-variant input capture and redundant resource pins when their owners cover the full reader lifetime. The context owns private commands and deferred publication data. |

### Which old tests define the new contract

In the same UE checkout, `Engine/Private/Materials/MaterialInstance.cpp`
lines 625–629 request a refresh with recreation disabled. In
`MaterialRenderProxy.cpp` lines 695–735 invalidation waits for asynchronous
expression and RDG readers. Recreation requires coordinated primitive render
state invalidation because cached draws reference the buffer.
`Renderer/Private/MeshPassProcessor.cpp` lines 153–165 bind the cached pointer.
`VulkanRHI/Private/VulkanUniformBuffer.cpp` lines 197–235 copy deferred update
inputs and order allocation and resource table changes on the RHI timeline.

The previous plan treated CPU preparation as a material snapshot boundary.
These paths support a simpler rule. A compatible update ordered before a draw
can supply that draw even if the cached command predates the update. A draw
ordered before the update must retain the earlier result. Parallel recording
completion and reference counts do not determine visibility. Serialize
conflicting readers or reject obsolete work before it can record stale bindings.

| Existing check | Disposition |
| --- | --- |
| [Retained range and lookup](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L853) | Explicit RHI release and recreation now exercise replacement, miss and republication with an unchanged representation. Stage 2 covers stable identity, hit and pixel checks for compatible updates while references are held. |
| [Mixed procedural sections](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L2798) | Independent expression caches now represent the two simultaneous values. The test still compares both halves of the output image. Production material values come from the owning proxy. |
| [Reverse completion](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L6498) | Keep the two explicitly created bindings and last-captured winner. This tests deterministic publication independently of scalar refresh. |
| [Collection binding](../../../../Engine/Source/Runtime/Renderer/Private/Scene.cpp#L254) | Keep world isolation, defaults, schema rejection and teardown safety. Scope the change to material values. Geometry, device generation and acquired RHI lifetimes retain their own guarantees. |

## Implementation Stages

### Stage 0: Audit owners and conflicting lifetime guarantees

- [x] Trace publication, binding, update and release through the owner matrix above.
- [x] Identify the [retained submission fixture](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L853)
  and [selection contract](../../UEStaticMeshCommandSelection.md) that currently require
  separate Vulkan buffers for overlapping values under the original policy. Classify each assertion
  against the UE ordering model above.
- [x] Separate explicit replacement and simultaneous section values from
  scalar refresh in the two fixtures. With changes based on `ce5a5c732`,
  Win64-Debug-DurinEditor passed four focused `StaticMeshRenderPreparationVulkanTests`
  cases in one process. `FStaticMeshRenderPreparationVulkanTests` covered
  `ClassifiesResolvedSectionsAndRecomputesPerViewFacts` and
  `SceneFeatureLevelMatchesComponentMaterialAndPSOSelection`.
  `FMaterialAnimationVulkanTests` covered `DynamicBatchesReflectResourceAndNumericUpdates`
  and `MaterialTimeChangesPixelsWithoutReplacingCachedCommands`. Runtime inputs
  are unchanged. This check covers the fixtures and adjacent regressions only.
- [x] Bound P1 to registered static producers. The [spline proxy](../../../../Engine/Source/Runtime/Engine/Public/Rendering/SplineMeshSceneProxy.h)
  inherits the empty `DrawStaticElements` and uses dynamic collection. Both
  built-in factories report GPUScene support. The [fixed custom payload](../../../../Engine/Source/Runtime/Renderer/Private/GPUScene.cpp#L185)
  requires a separate extension for spline instance data.

### Stage 1: Publish scene collections independently

Depends on Stage 0. Start with two worlds sharing one material, one default
consumer and a persistent static draw per world. Record buffer IDs, command
slots, update counts and pixels before migrating the binding.

- [x] Move collection allocation and updates from `PrepareCollectionUniforms`
  to scene publication. Publish defaults once per compatible collection
  definition. Preserve absent-scene defaults, reject incompatible schemas and
  avoid Renderer dependencies in Engine. Order map mutation after prior readers.
- [x] Remove collection arguments from material UB creation and refresh.
  Bind direct ranges for vertex and pixel stages. Delete the collection branch
  of resource-table indexing and the cache-owned collection buffer map.
- [x] Replace the owner clearing in [Publish](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/MeshPassProcessor.cpp#L274).
  Keep direct bindings alive through recording. On default/override switches,
  removal, schema change or device replacement, invalidate affected commands
  before releasing old bindings. Reject pending builds with obsolete bindings.
- [x] Prove that alternating worlds and changing values preserve material UB
  identity and compatible commands. Test removal, restoration, incompatible
  schema, masked shadows, hit proxies and world teardown with a pending reader.
  Exit with zero scene collection references in material resource tables.

#### Stage 1 evidence and remaining differences

The offscreen fixture extended `WorldSnapshotsDriveForwardGBufferAndMaskedShadowValues`
on `d3b2f6385` with a persistent masked triangle in two override worlds and
one default scene. Win64-Debug-DurinEditor used a GTX 1060 6GB, Vulkan 1.4.312,
driver 0x91908000. CPU contention was uncontrolled. The probe primed each
scene and read back 192×108 RGBA8 pixels. No elapsed-time gate applies.

| A, B, default, B edited, A | Before | Direct bindings |
| --- | --- | --- |
| Material UB identity within run | 0x28BA4D16E00 | 0x146BB26F460 |
| Collection members in material table | 1 each | 0 each |
| Forward slot and persistent hits | 0 and 1 each | 0 and 1 each |
| World-driven material table changes after first use | 4 | 0 |

Temporary probes in ignored logs `20261215-154557-333111-35672-StaticMeshRenderPreparationVulkanTests.log`
and `20261215-154942-408239-40648-StaticMeshRenderPreparationVulkanTests.log`
were replaced by assertions. Before migration the material cache refreshed
five times including the first publication. The direct path has no collection
member to update. The test checks direct fragment bindings, stable override
identity and revision, pixels across world changes, removal and restoration,
schema rejection, masked picking and shadow output. A delayed CPU reader
holds the actual range through scene teardown. Device rejection uses the
generation fixture. No physical device change was forced.

UE 5.8 `Engine/Private/Materials/ParameterCollection.cpp` lines 1149–1156 and
1189–1218 order recreation after readers and update compatible buffers in place.
Durin snapshots can be removed or replaced under one ID. Switching between
a default and an override changes the cached pointer. A targeted scan on
binding changes reuses primitive invalidation and revision checks. Compatible
value edits skip that scan. Only the render thread reads the map.

Stage 1 permitted multiple historical defaults per ID until device release.
Stage 3 replaced that policy with collection-owned defaults and a lookup
by ID. Retained draws hold their selected ranges through recording.

The final Vulkan selection on the Stage 1 changes based on `d3b2f6385`
passed all seven cases. It covered the four Stage 0 cleanup cases plus the
collection fixture, `HitProxyIdsRespectDepthBackgroundAndCacheInvalidation`
and `PostProcessMaterialsRunBeforeDisplayMappingAndBypassFailedOrDiagnosticSlots`.
All 184 `RendererSceneContractTests`, 108 `MaterialRuntimeTests` and 40
`MaterialCompileLifecycleTests` passed. The `all` build passed for the
shared cache layout change. Test selection targeted the affected runtime
contracts and consumers. Unrelated editor and asset suites were built where
included in the preset, without running the entire affected set.
The first baseline probe referenced a
counter absent from public telemetry. A temporary material refresh trace
replaced that probe before collecting the baseline.

### Stage 2: Preserve logical material identity across compatible updates

Depends on Stage 1.

- [x] Reuse one cached draw across A, draw, B, draw in submission order.
  Expect A then B. Also prepare a command under A, publish B before its first
  ordered use and expect B. Test scalar values, compatible textures and
  fallback resources under immediate and threaded RHI. Delay execution and
  reverse worker completion without reversing submission order.
- [x] Order CPU table reads and mutations consistently with physical updates.
  Prevent a draw from mixing old textures with new constants. Keep in-flight
  references alive. Audit production providers for independently authored
  material values and give them independent owners. Remove `GetRefCount() > 1`
  from update policy in the same migration. Avoid per-command value copies.
- [x] Keep the logical binding stable for scalar, vector and compatible texture
  changes. Recreate on incompatible layout or device loss. Reevaluate affected
  pass admission on shader, depth or render-state changes. Reject stale entries
  before replacement. Test retained scalar updates with a live cached command,
  plus recording rejection and retry after incompatible replacement.
  Update selection tests and documentation together.
  Exit with unchanged compatible command slots and correct ordered draws.

#### Stage 2 evidence and ordering boundary

On the changes based on `7ba3e9986`, copies from one proxy share its cache.
Independently authored procedural sections use separate caches.
`FUniformExpressionCache` delegates byte, resource and layout comparison
to `FUniformBuffer::Update`. Shader layout changes retire dependent static
commands before releasing the binding. Compilation, depth eligibility and
pipeline changes keep their existing admission checks.

Durin resolves resource members at recording time and selects constant
allocations at replay. The render thread updates materials on the immediate
list outside render passes. Both branches of
[parallel mesh recording](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/MeshDrawCommandInstancing.cpp#L169)
currently join the recorders. Resource owners must assume that recording
can outlive dispatch. CPU publication cannot overtake earlier member reads.

[Ordered replay](../../../../Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp#L4559)
prepares both uses under A, records one on each side of the update, finishes
the second worker first and delays submission. Inline and threaded replay
observed matching constant and sampler pairs. The
[cube fixture](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L6787)
verified pixels, persistent hits, slot, revision and logical binding across
scalar, vector, texture and fallback edits. The classification fixture
rejects stale bindings before adding a command to a pass and retries after
republication. Explicit release exercises recreation without a device fault.

Win64-Debug-DurinEditor passed the `all` build and all 201
`RHICommandListTests`, 184 `RendererSceneContractTests`, 108
`MaterialRuntimeTests` and 40 `MaterialCompileLifecycleTests`.
The seven Stage 1 Vulkan cases plus classification, shared material facts
and cube sampling passed in both inline and threaded runs. Logs confirmed
each execution mode. Coverage targeted the affected contracts and consumers
without running every Editor or asset suite.

### Stage 3: Drain deferred material updates before mesh processing

Depends on Stage 2.

- [x] Publish collection defaults with the owning definition before draw
  preparation. Replace first-use default creation and the renderer's
  per-payload history with an ID-based default lookup. Test actual default
  edits, cooked defaults, two independent IDs, schema changes and teardown.
  Remove the synthetic same-ID historical default requirement alongside
  that migration. Preserve independently authored world overrides.

- [x] Register first use and queue invalidations on the proxy. Deduplicate by
  proxy and relevant feature level, let recreation dominate refresh, cancel on
  release and preserve requests arriving during a drain. Repopulate after
  device recovery. Include shader completion, fallback and late dynamic proxies.
- [x] Publish material resources before static mesh addition. Use the same
  owner for dynamic-only, prepare-only and hit-proxy callers. Express command
  list requirements at the producer. Keep Engine independent of Renderer.
- [x] Delete draw-time expression updates, `GetMaterialGroup`, its preparation
  flags and duplicate collection update maps. Keep view grouping only for
  actual per-view data. Exercise repeated invalidation, deletion before drain,
  pending shader recovery and an unchanged frame. Exit with one refresh per
  dirty eligible proxy and no writes on a warm draw.

#### Stage 3 implementation and verification

UE 5.8 `Engine/Private/Materials/ParameterCollection.cpp` lines 100–119 and
922–945 update and remove the asset's default after outstanding RDG readers.
Durin [publishes the definition](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialParameterCollection.cpp#L25)
on load or edit. A default edit preserves shader identity and world
overrides. Schema edits replace the buffer and request shader updates.
Cooked materials retain the loaded collection asset through a transient
reflected property after stripping the editor graph. The shader map
supplies only IDs and schemas to render proxies.

UE 5.8 `MaterialRenderProxy.cpp` lines 925–942 move the pending set into
an evaluation task. Durin still evaluates on the render thread. Its
[proxy drain](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialRenderProxy.cpp#L30)
takes a set of first-use and dirty proxies. Configured proxies already
separate feature levels. The renderer supplies sampler and fallback
resolution at publication. Mesh, hit-proxy and post-process bindings
consume the same typed members. Removed the per-pass surface copies,
draw-time uploads, static build map and redundant cache output parameters.
The qualification CSV no longer reports surface preparation calls.

[Recording](../../../../Engine/Source/Runtime/RenderCore/Private/RDG/RDGParameters.cpp#L746)
reconstructs the worker scope from graph-owned inputs. Mutations can join
outstanding render-thread-dispatched readers independently of the caller's
stack. UE 5.8 `RenderGraphBuilder.cpp` lines 676–685 wait on the final
async execution task. Durin tracks individual unfinished recordings until
P2 can provide a graph completion task. P2 owns graph retirement, result reduction and
the removal of synchronous mesh pass joins. The view and graph must stay
alive during recording.

The [lifecycle test](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L4466)
observed zero refreshes while pending, one after repeated invalidation,
one for an invalidation during the drain, zero on the unchanged drain
and one after recreation. A canceled proxy produced none. The first
[default edit test](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L4945)
lost one draw because a value edit scheduled shader work. Restricting that
request to schema changes restored both sections and the override pixels.
Expanded fallback coverage also exposed an uninitialized error material
buffer. Device initialization now publishes it with the default textures.

Verification on the Stage 3 changes over `f79d368f5` used Win64 Debug.
The Editor `all` build passed, along with 309 render contract, 184 renderer
scene contract, 108 material runtime, 40 compile lifecycle and 6 cook tests.
The Game qualification replay loaded the cooked leaf in a separate process,
checked the retained default normal binding and passed pixel comparisons.
The selected Vulkan cases passed in threaded (18) and inline (10) modes on
a GTX 1060 6GB. CPU load was uncontrolled. These runs check correctness
only. Other Editor suites and the collection timing workload were excluded.

### Stage 4: Make shader and vertex factory binding read-only

Depends on Stage 3.

- [x] Separate shader creation requests from published shader lookup.
  Keep permutation selection, minimal pipeline state and parameter packing
  on workers. Preserve distinct pending, unsupported and failed outcomes.
  Avoid eager creation of unused permutations.
- [x] Move existing spline UB updates to proxy creation and dynamic updates.
  Move non-GPUScene primitive writes to the owning scene update, retaining
  batch-specific inputs where needed. Remove immediate-list access from the
  shared factory binding API and migrate static, dynamic and hit-proxy callers.
- [x] Verify ordinary, mirrored spline and non-GPUScene inputs, including
  changes after first use. Exit when worker binding cannot create or mutate
  resources. Full spline payload layout and shader migration are independent
  of P1. Use the UE capability split when that work lands.

#### Stage 4 implementation and verification

UE 5.8 `RenderCore/Public/Shader.h` lines 405–417 permit a synchronized
first creation on a miss. Durin already creates selected stages during
[material shader preparation](../../../../Engine/Source/Runtime/Engine/Private/Shader/MaterialShader.cpp#L416).
The completed map now publishes the pointers it owns. The render-thread
request retains pending, canceled and failure handling. A metadata-only
map returns null on optional RHI lookup. No additional variants are requested.

UE `Engine/Private/SplineMeshSceneProxy.cpp` lines 91–107 and 149–163
use instance data on supported desktop paths and a multi-frame buffer
otherwise. Durin keeps its current shader layout. The [spline proxy](../../../../Engine/Source/Runtime/Engine/Private/Rendering/SplineMeshSceneProxy.cpp#L46)
publishes one buffer for all LODs, preserves its identity on edits and
restores it after device release. UE `PrimitiveSceneProxy.cpp` lines 735–759
check factory requirements before updating primitive uniforms. Durin's
scene info owns the retained fallback because it owns the static batches.
Their transform and custom data come from one proxy. Dynamic overrides
retain individual single-frame ranges. This removes the old batch-ID map
and its instance-removal contract.

The [command builder](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/MeshPassProcessor.cpp#L594)
packs parameters directly from retained inputs. Static, dynamic and
hit-proxy calls share the command-list-free factory method. The context
no longer carries a prepared factory binding or duplicate resource pins.
Command construction can run on a worker. The current dispatcher still
requests shaders and captures a pipeline per variant before building the
range. Stage 5 owns that scheduling change and the remaining pipeline
identity cache boundary.

Validation over `dd18d41b2` used Win64 Debug and a GTX 1060 6GB with
Vulkan 1.4.312. CPU load was uncontrolled. The Editor `all` build,
184 scene contracts and 89 shader contracts passed. The focused Vulkan
selection passed in threaded (18) and inline (12) modes, including
mirrored splines, hit proxies and independent geometry. The independent
factory fixture exposed a missing deformation buffer on directly submitted
geometry. Publishing it at geometry creation covers both submission paths.
The [owner checks](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L2182)
verify that a transform change records an update, a repeated transform
records none, and dynamic batches retain distinct ranges. Two additional
PSO cases and the directional shadow occlusion case passed, including a
visible spline edit and device invalidation. The Game target replayed all
eight cooked draws against the Stage 3 corpus. These checks cover resource
ordering and rendered behavior. They do not measure throughput.

### Stage 5: Build directly from dirty primitive ranges

Depends on Stage 4. Keep scheduling synchronous until P1 Stage 3.

- [x] Freeze batch and material references before dispatch. Move pass iteration,
  `AddMeshBatch`, variant choice and command construction into the range.
  Eliminate the pass-specific 32-variant input queue and per-variant pipeline
  capture. Preserve deterministic merge order.
- [x] Retain one publication writer and validate owner, list, revision, binding
  compatibility and generation. Delay a worker across replacement and teardown.
  Probe one dirty primitive and the P1 bulk case with reversed completion.
- [x] Repeat P1 scene contracts, static and shadow Vulkan cases, material
  updates and device recovery. Verify no per-variant preparation on the
  dispatching thread and no worker cache writes. Record work counts, update
  lasting contracts and return scheduling to P1. Keep the existing consumer
  comparison and quiet baseline gates under their owning plan.

#### Stage 5 implementation and evidence

[Capture and build](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderer.cpp#L387)
follow UE 5.8 `PrimitiveSceneInfo.cpp` range sizing and traversal. The
producer still runs inline. Capture takes published shader references once
per program and retains the resources needed by the batch. It prepares
zero pipeline variants. Workers select passes, shaders and variants and
pack bindings into private commands. Publication interns the minimal
pipeline and canonical RHI states so precache and submission share a PSO.

Durin requests missing shader stages on RenderThread. Unlike UE's lazy
RHI shader access, the worker can only read published stages. A cold
query can therefore delay persistent caching until the next scene update.
The existing dirty queue coalesces requests for affected live owners,
including hidden ones. No second build runs at publication. The existing
view path can draw an uncached variant. P1 retains its forced pending
test and first-consumer comparison.

[Worker checks](../../../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp#L6235)
over `023d17f93` used Win64 Debug Editor, GTX 1060 6GB, Vulkan 1.4.312
and uncontrolled CPU load. One shadow-only primitive produced three
commands. Nine ranges completed in reverse order with zero published
commands before merge and 171 after merge (3 plus 8 × 3 × 7). The test
checked each owner's first slot in capture order. It rejected stale
generation, replacement and teardown results. These are warm work
counts. The original pass-major traversal and cold request timing are
different, so elapsed times cannot establish a speedup.

The Editor `all` build and 184 scene, 89 shader, 108 material runtime
and 40 material compile lifecycle tests passed. The focused Stage 4
Vulkan selection passed in threaded (18) and inline (12) execution
including device recreation, material updates and the new range checks.
Two PSO tests and both directional shadow qualification cases (occlusion
and five boxes) passed. The feature-level test now collects the shadow
batch because its index can differ from the receiver's. Win64 Debug Game
replayed all eight cooked draws from the Stage 3 corpus.

## Validation

Use [build selection](../../../Agents/BuildAndRun.md) and [test selection](../../../Agents/Testing.md#choose-execution).
Cover Engine, Renderer, RenderCore, RHI, Vulkan and project consumers when
their contracts change. Expand to an all build for shared ABI changes that
bounded targets cannot cover. Record revision, configuration, workload,
device and CPU contention. Treat elapsed time as advisory. Gate on rendered
output, update counts, command reuse, deterministic ordering and lifetime.

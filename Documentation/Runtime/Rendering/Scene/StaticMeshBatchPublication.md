# Retained StaticMesh Batch Inputs

Summary: StaticMesh publishes geometry, material inputs and cached commands for independent selection by each view.
Modules: Engine, Renderer

Last reviewed: 2026-12-30

## Publication boundary

At [scene attachment](SceneRepresentation.md#primitive-scene-updates),
`FPrimitiveSceneInfo` calls the proxy's `DrawStaticElements` on the render thread.
`FStaticMeshSceneProxy::EnumerateLOD` visits ready sections, resolves their
material slots and assigns exclusive shadow coverage.
Local, ISM and Spline share the virtual `GetMeshElement` and
`GetShadowMeshElement` builders. Publication submits each variant through
`FStaticPrimitiveDrawInterface::DrawMesh`. The call borrows the requested
material binding. The scene's `FStaticMeshBatch` retains that request alongside the
geometry, section index and LOD selection. The geometry record's typed
binding supplies the vertex factory type and keeps draw resources alive.
A null binding selects the default material for the scene feature level and global quality.

Each worker range classifies its primitives directly in their existing
relevance arrays. It collects indices of cacheable meshes and calls
`AddMeshBatch` for each enabled cached pass. The processor checks mesh usage
and material eligibility, selects shaders and builds at most one command
per mesh and pass. Scene depth is always reversed-Z.
A mesh eligible for Forward, GBuffer and ShadowDepth occupies three slots.
The batch list groups consecutive sections of each LOD into ranges.
A view visits every matching range in submission order, including repeated
runs of one LOD. Each section retains its geometry segment and factory
binding. All LODs share the same scene owner. Selection carries its handle
and mesh index. The bound submission resolves current GPUScene addresses. Each proxy declares static and dynamic participation
independently in `GetViewRelevance`. An empty publication never triggers
`CollectMeshBatches`. A mixed proxy must gather only additional geometry
for the selected view, purpose and LOD. Static mesh proxies default to
static participation. Dynamic extensions use the same enumeration on the
selected LOD. Each emitted section needs its own collector batch ID.
A dynamic ISM extension keeps the stable row ID separate from that ID.

Relevance selects by submitted mesh index. Selection checks that the
primitive's list is still current, then indexes `StaticMeshRelevances` by
that mesh index. A bit in `CommandInfosMask` identifies each published
pass. The mesh's `CommandInfosBase` plus the number of lower set bits
addresses one slot in the primitive's contiguous `StaticMeshCommandInfos`.
That slot indexes scene storage. The prefix layout is independent of
pass traversal order. A single-command insertion shifts following bases.
A missing bit or unfilled slot supplies no command.
The cache task joins its private ranges and writes the shared indices in
capture order. Its completion makes the indices ready for every view.
[Frame preparation](../Pipeline/RendererFramePreparation.md#ownership-boundary)
orders readers and abort cleanup after this task.
Resubmission retires the slots
before installing the replacement list, including when the count stays the same.

For a shadow-casting LOD with multiple contiguous section index ranges, the proxy
can also submit a single shadow-only batch. Every section must support opaque,
single-sided shadow depth at the scene feature level without vertex displacement.
Water, masked, translucent or unavailable materials keep section-level shadow
draws. The combined batch reuses the LOD index buffer and the first compatible
section's material proxy. It sets `bUseForMaterial` to false. The section batches
then set `CastShadow` to false.

Each `FMeshBatch` borrows one `FMaterialRenderProxy` and shares one vertex
factory input binding and primitive topology across all elements. Providers
split batches at material or topology boundaries. Published sections use
the record's topology. Inline elements use the batch's transient topology.

Workers read the selected binding and its published uniform cache directly.
Passes query the default proxy at the same feature level and global quality.
Shadow substitution preserves the original material's raster state.

The proxy owns persistent instance rows in `FInstanceSceneDataBuffers`.
Geometry capability tables remain independent of those rows.
Static publication requires `PrimID_FromPrimitiveSceneInfo` at `DrawMesh`.
Providers using `CollectMeshBatches` choose `EPrimitiveIdMode` per batch.
ISM publishes positive and negative winding variants for each section or
unified caster even when the row array is empty. The two mesh indices retain
one logical section ID. Neither stores an instance address or run page.
The receiver and each cascade select only nonempty signs using world winding.
A supported group remains one draw when automatic merging is disabled.
GPUScene supplies the live selection before Instance Culling chooses direct
or indirect submission. Grouped runs carry offsets
relative to the published primitive base in GPUScene order. Only batches
requesting dynamic shader data contribute frame allocations. See
[GPUScene submission](GPUScene.md).

The proxy publishes custom numeric data through scene updates. Views select
LODs and resolve instance IDs from the current primitive data. Numeric
changes preserve stable material inputs. See [material numeric data](../Materials/MaterialCustomData.md)
for the independent instance-data contract.

## Capture and update rules

`DPrimitiveComponent::IsVisible()` reads the component flag. `ShouldRender()`
also accounts for a hidden owner and guides PSO priority. `FPrimitiveSceneInfo`
keeps [partition cell primitives](../../World/LevelSystem.md#incremental-streaming-work)
hidden while their Level is invisible. Adding or replacing a proxy captures
the current Level state. The [scene update](SceneRepresentation.md#primitive-scene-updates)
applies transitions to attached members and combines both visibility inputs
before view culling. Changing actor visibility while a cell is hidden updates
the intent used when the cell becomes visible again. A level-only change
does not require resubmission of static mesh batches.

The render thread publishes dirty uniform caches before dispatch. Workers
classify batches from the installed material and populate mesh relevance.
Collection invalidation checks the proxies on the published meshes and
the scene default. Cached view selection reads published facts and commands.

Author LOD layout, section geometry and screen sizes before resource publication.
For live geometry replacement, retire the existing resources and publish through
`InitResources`. Publish an availability-only change through
`SetLODReady_RenderThread`. These paths invalidate occlusion feedback in
scenes using the render data. Live geometry must fit the primitive's published
bounds. Changes to those bounds follow the scene proxy publication path.

| Change | Next capture behavior |
| --- | --- |
| No input change | Reuse the publication and per-batch material references |
| Material publication on the same proxy, including inherited changes | Update uniform resources and invalidate commands when their bindings change |
| Material shader or compilation state changes | Resubmit static meshes before command caching to reevaluate unified shadows |
| Material slot replacement | Resubmit the primitive’s static meshes with the new proxy |
| Missing material or out-of-range slot | Select the default binding and its resource. Reject the section if the default is unavailable |
| LOD screen size, readiness, count, layout or geometry record replacement | Resubmit affected primitives when the resource change is published |
| Transform, bounds or custom numeric data | Update GPUScene rows and retain stable inputs for unchanged winding |
| ISM row edits, replacement, relocation or parent mirror | Refresh GPUScene and select the current nonempty signs from the retained pair |
| Spline deformation with stable raster state | Update the existing multi-frame uniform, bounds and GPUScene while retaining the mesh list and cached commands |
| Spline front face or orientation policy changes | Read the updated proxy state and rebuild the primitive's commands from the existing list |
| Spline uniform identity changes | Republish the bindings and rebuild commands. Earlier captures retain their own RHI reference |
| Resources released | Reset asset publication and release asset references through the existing retirement path |

Resource changes reach scene lists through render-data notifications. Section and binding changes must publish
a replacement immutable geometry record. Mutable edits to an already published
record are outside the geometry contract. LOD selection still runs separately
for each receiver/shadow view and preserves unavailable-LOD fallback.

## Static command relevance

For a material update, the render thread groups affected proxies by scene,
including the default proxy used by fallback draws. Each scene scans its
primitives once for the batch. The first request removes cached commands
before their borrowed uniforms are released. Further requests while queued
can require static mesh resubmission without another removal.
Resubmission reevaluates unified shadow eligibility before command caching.

Each published mesh references one geometry segment. Scene publication records
pass classification, instance count, section identity, triangle count and an
optional translucent center alongside the cached command indices. Receivers,
sky faces, cascades and editor picking select commands directly. An eligible
empty slot emits no frame build. Wireframe and unsupported variants use
frame-local build requests. Each request selects a mesh index and destination
passes from the current list. Scene update keeps that list and its command
storage stable from selection through draw recording. Water depth and color
can take separate paths. Frame construction consumes the requested passes
and independently gathered batches. A missing eligible slot stays with scene
publication even when another section of that proxy is dynamic.

Only frame builds require view material grouping. The pass orders cached and
new inputs together, using per-view depth for translucency. Persistent custom
channels stay in the scene allocation.

See [Epic's mesh drawing pipeline documentation](https://dev.epicgames.com/documentation/en-us/unreal-engine/mesh-drawing-pipeline-in-unreal-engine)
for cached and dynamic command lifetimes.

## Command-local Section resources

The scene owns published commands. Receiver and cascade preparation select
the current primitive's submitted mesh and pass before requesting
shaders or a pipeline layout. Eligible local StaticMesh draws use the exact
published geometry record and binding. The static draw interface records
cache eligibility once per mesh. It checks
one element, immutable geometry and binding identity, binding opt-in
and persistent addressing. Producers declare
view-dependent arguments and external bindings outside scene invalidation
on the batch. Either declaration excludes caching. Material readiness
and pass availability remain separate from these structural checks.
Frame preparation skips requested passes that do not apply to the material,
participation flags or vertex factory before counting resource attempts.
A source with applicable passes counts as rejected if none can prepare a
draw. Water shading and depth share this source accounting.
Local and ISM use the Local factory. The Spline factory opts in when the
published binding retains its multi-frame deformation uniform. Cached workers
and frame builds resolve current spline deformation and ordinary transform
winding from the scene owner. Spline updates join any
outstanding cache build before modifying the proxy. Each pass combines
these inputs with its material and view policy before selecting shaders. A view
override such as wireframe can still request a frame build.

Primitive addressing and a signed scene range can be cached. An explicit
row, a borrowed list of runs or a submission allocation cannot. A range
requires one indexed geometry instance at base instance zero without
instance streams. Other geometry uses individual rows to preserve authored
instance addressing. Range winding belongs to the mesh. Capturing the
primitive transform must preserve it. Static publication and dynamic ISM
share `FMeshBatchElement::SupportsSceneInstanceRangeFor`. Publication
records the result for reuse by pass builders and view selection. Water
and sorted translucency require individual rows for range inputs. One build request expands the logical section in
authored order, resolves each stable row against GPUScene and skips inactive
rows. The opposite signed entry contributes no second expansion. Other
sections of the LOD can still use cached ranges.
View-only providers stay frame-local. Water depth and shading select
independently. The [GBuffer layout](../Pipeline/GBuffer.md) is fixed for the device.

Scene publication resolves cached material bindings before view selection.
A single slot read identifies a direct command or its shared state bucket.
Only the pass selects the slot. Water depth and shading have independent
slots. Wireframe receivers take the frame path.
The immutable factory input owns the RHI declaration and geometry streams.
Construction checks stream slots, strides and rates against the declaration
once. It reserves the scene ID slot for submission and derives the minimum
complete-stride capacity across streams of each rate. A stream may specify
a logical end within its buffer. Geometry instance streams exclude command
sharing and scene ranges. The reserved scene ID slot has no such effect.
Each `FMeshBatchElement` supplies its draw range and optional index view.
Spline uniform revisions share the original input and elements.
Selection checks the live list and input without reconstructing the pass description.
For a cacheable batch, registered cached pass and supported view mode,
an empty slot contributes no draw. Pass rejection needs no separate bit.
A later material or scene update can publish commands for the affected
primitive even while it is hidden. Selection never requests a retry.
Overlapping cascades share the scene command without a second per-view
resource cache. Each keeps its own visibility, instance mapping and bias.

Publication owns binding identity and uniform readiness. Selection checks the
owner and mesh list. The render thread validates the borrowed storage before
merging commands into the pass. The scene keeps commands immutable
through culling and parallel recording. Recording finishes before removal,
slot reuse or release. Only ineligible work queues a dynamic request.
Each published static segment selects one element. Multi-element
view batches use the [pass task and element mask](GPUScene.md) with
frame-local storage. A dynamic build never writes a persistent slot.
Scene changes drive republication. Scene update resets the
storage when renderer resources change and RHI release clears its entries.
Sky capture can precede the main view after invalidation. It publishes dirty
commands once. Each face depends on that publication at relevance. A missing eligible sky command
prevents publication of an incomplete cube. The next scene update can retry.
Device teardown invalidates all borrowed commands.

## Primitive and instance transforms

The proxy stores its forward matrix and winding. On attachment, movement or
instance replacement, the instance buffer composes the forward matrices and
updates bounds in place. Channel edits leave these rows intact. Winding is
negative or positive for drawable transforms and zero for degenerate inputs.

Static sections read the primitive transform from GPUScene. Dynamic batches
carry their own matrix by value for sorting and independent submissions.
Parallel preparation can finish after the proxy changes without retaining the
instance array. Dynamic batch validation checks bounds and channels without
inverting matrices. Persistent data is validated during scene publication.

[GPUScene packing](GPUScene.md#values-and-packing) computes the origin-relative
inverse, preserving shear. Inactive rows drop out of the signed selection.
Gather workers read immutable group metadata without reading GPUScene rows. Dynamic allocations on the render thread
can move the instance array during collection. At pass capture,
`FGPUScenePrimitiveCollector::GetPersistentInstance` resolves the stable ID and checks
the current row together. Inactive instances are skipped individually.

The collector checks purpose, binding identity, LOD, segment bounds and
duplicate batches. Record publication and inline collection use the same
admission step. It removes zero-count draws in order, preserves surviving
element IDs and rejects the entire submission on duplicate drawable IDs or
invalid draw ranges. Publication returns a null record on failure. Dynamic
providers omit unavailable resources. `FMeshBatchCollector::Add` keeps only
accepted batches. Skipped submissions consume no GPUScene row and do not
affect other batches from the same primitive.
The 64-bit mask limits each submitted batch to 64 drawable elements after
empty draws are removed. Providers submit additional batches with distinct
batch IDs for larger sets. A geometry record may contain more sections.
A batch selects one section by index or submits the entire record subject
to the same limit. The collector rejects oversized batches before GPUScene
allocation. Pass setup consumes the admitted elements. Sorting, material resolution
and shadow bias remain view dependent.

## Lifetime

A provider exposes its persistent slots through read-only `GetUsedMaterials`.
Scene attachment registers each occurrence, including duplicates. Detach
unregisters them even before the first packed scene update. The component
[recreates render state](SceneRepresentation.md#deferred-primitive-recreation)
when its bindings change. Test providers without components must remove or
replace their primitives before dropping a material owner. Retirement
requires an empty scene reference map. A detached batch cannot be submitted
again. Missing slots resolve during a fresh selection.

Mesh batches borrow their material proxy through mesh setup. Fallback
preserves backend, feature level and quality. Instances sharing a shader map
still read their own binding's uniform cache. The scene and default collection
resources supply collection buffers. Command generation reads these published
bindings without evaluating uniforms. Recording uses the resolved RHI bindings.
No asset or scene-proxy pointer is retained in a published batch. Persistent
renderer tables also retain these owners until eviction or service reset. Each table cache trims unused entries above 512 while retaining the
current submission working set. Owners retire after the last frame/cache
reference releases them, using existing RHI lifetime rules; publication does not
introduce a device wait. Join setup tasks before changing their source batches.

## Validation observation

The 2026-10-19 Win64-Debug-DurinEditor diagnostic comparison used 128 ordinary
StaticMesh proxies, three available LODs, one shared material and four view
collections. Legacy and retained input collection alternated in one process,
with 30 warm-up pairs and 120 measured pairs in each of three rounds. Median
input-preparation times were 8.5443/7.7314 ms, 8.7017/7.7601 ms and
9.9645/8.6021 ms (legacy/retained), a 9.5-13.7% reduction in this phase.
This excludes subsequent draw preparation, resource creation and GPU work.

The shadow qualification's 97 images and metadata matched the previous path
byte-for-byte. Three end-to-end before/after runs showed substantial host/GPU
variation, so they establish no whole-frame performance improvement. Measurements
used Debug/Tracy, Vulkan validation and a GTX 1060 6GB outside an exclusive quiet
GPU lane; all timing is diagnostic. Local reports, raw paired samples and shadow
samples are under ignored `Build/StaticBatchPublication/`, against baseline
`15019f9bbf933d1bd753ab79f20f878bbd42c4e8`. Temporary comparison tests and CSV
instrumentation were removed after validation.


### Section preparation observation

The follow-up against baseline `bb6223be3` split collection, publication/LOD
facts, material resolution, draw-description lookup, worker assembly and
finalization. Across three 128-caster runs, collection was the largest measured
range (16.74 ms median of run medians, including receiver and cascade views),
followed by resolution (4.62 ms); sorting/finalization was about 0.64 ms. Nested
ranges and concurrent worker times must not be summed into frame wall time.
Additional admission/capability measurements confirmed that instance validation
is a substantial remaining cost; this optimization preserves that validation.

After removing the detailed timers, an in-process comparison alternated the
previous preparation path and stable Section tables for 128 ordinary meshes,
three available LODs, ForceLOD0, one shared Opaque material, a receiver and three
shadow preparations. Each of three rounds used 30 warm-up pairs and 120 measured
pairs, alternating execution order. The paired logical-preparation medians were:

| Round | Previous path | Stable Sections |
| --- | --- | --- |
| 1 | 19.0785 ms | 17.7444 ms |
| 2 | 19.1710 ms | 17.8968 ms |
| 3 | 19.2800 ms | 18.3179 ms |

This is a 5.0-7.0% reduction for the measured CPU logical preparation, excluding
resource preparation, submission and GPU work. It is Debug/Tracy diagnostic
evidence, not a Release/FPS or exclusive-lane performance gate. Separate full
shadow qualification covers five-box and 128-caster fixtures; small-scene
results do not establish a material improvement. Raw stage CSVs, paired CSVs,
reports and capture hashes are in ignored `Build/StableSections/`. Temporary
profiling, comparison controls and test cases were removed after validation.

### Admission and transform reuse observation

The historical comparison against baseline `e6ee124a0` included both
transform and value caching. Its timings do not isolate the benefit of
transform reuse or measure the current publication path. A temporary reference comparison
covered 1,024 input transitions, including mirrored/singular/nonfinite matrices,
normal-matrix overflow, invalid/restored bounds and custom data, LOD/binding
changes, duplicate batches and changing dynamic geometry. Cached and uncached
admission outcomes agreed for receiver and shadow collection; resolved valid
transforms and full prepared outputs also agreed. One unchanged batch built its
inverse once across four collections and preparation, without bypassing dynamic
element validation.

The same 128-mesh, three-LOD, ForceLOD0, shared-Opaque-material fixture alternated
uncached and shared admission within one process. Each of three rounds used
30 warm-up pairs and 120 measured pairs, with alternating order:

| Round | Uncached admission | Shared admission |
| --- | --- | --- |
| 1 | 17.9206 ms | 15.7859 ms |
| 2 | 17.8020 ms | 15.7328 ms |
| 3 | 17.8675 ms | 15.7567 ms |

This is an 11.6-11.9% reduction in median CPU logical preparation for a receiver
and three shadow views. It excludes resource preparation, submission and GPU
work. These Win64-Debug-DurinEditor/Tracy timings are diagnostic, not a Release
or frame-rate claim. Raw paired samples and reference/regression reports are
under ignored `Build/AdmissionReuse/`. Temporary comparison tests and controls
were removed after validation.

Validation passed the incremental `all` build, 149 cases across
`StaticMeshRenderPreparationVulkanTests`, `RendererSceneContractTests`,
`SplineTests` and `RendererResourceReloadVulkanTests`, and four cases in
`DirectionalShadowBaselineVulkanTests`. All 97 baseline
shadow images and their metrics file remained byte-identical to `e6ee124a0`.

# Retained StaticMesh Batch Inputs

Summary: Ordinary StaticMesh retains geometry and material references and shares admitted batches across views of the same submission.
Modules: Engine, Renderer

Last reviewed: 2026-12-20

## Publication boundary

On registration, `FPrimitiveSceneInfo` calls the proxy's `DrawStaticElements`
on the render thread. The proxy submits one material batch per section of each ready LOD through
`FStaticPrimitiveDrawInterface::DrawMesh`. The call borrows the requested
proxy. The scene's `FStaticMeshBatch` retains that request alongside the
geometry, vertex bindings, section index and LOD selection. A null request
selects the default material during capture. Command
caching captures this list before visibility. The scene cache task may
traverse it concurrently with read-only view collection. For each enabled pass registered with
`CachedMeshCommands`, the scene calls the processor’s `AddMeshBatch` with the
submitted batch, all local elements, the proxy and the batch’s list index. The
processor checks batch usage, material and vertex factory support before building
one command per eligible mesh and pass. Scene depth is always reversed-Z.
A mesh eligible for Forward, GBuffer and ShadowDepth occupies three slots.
The batch list groups consecutive sections of each LOD into ranges.
A view visits every matching range in submission order, including repeated
runs of one LOD. Each section retains its geometry segment and factory
binding. Its GPUScene demand is zero for a factory without GPUScene and
otherwise at least one, derived from the segment draw. View collection
still resolves the current persistent instance mapping. Proxies that submit no static meshes use
`CollectMeshBatches`, including explicit render instances.

A prepared static draw carries its index in the submitted list. The primitive
retains that list while the view uses it. At command selection, the scene info
checks that the list is still current, then indexes `StaticMeshRelevances` by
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

Each selected static batch retains the selected `FMaterial` and
`FMaterialRenderProxy` in `FStaticMeshBatchInputs`. Copying the batch for
a view carries only this selection. The original request stays with the
static publication so later captures can recover from fallback. Dynamic
providers retain one proxy per element, in `PublishedMaterials` for published
geometry or in the element itself for inline geometry. A collected snapshot
can survive provider replacement. The render thread resolves fallback and evaluates
parameters before workers read the installed material state. A pass that
substitutes shaders also selects the corresponding proxy. Shadow substitution
preserves the requested material's raster state.
Both static and dynamic batches use the collector admission and renderer
capability checks.

Persistent instance source snapshots are published independently through
`FInstanceSceneDataBuffers`; they are not copied into geometry capability tables.
Providers declare `EPrimitiveIdMode` and stable source instance identity during
collection. Renderer resolves validated GPU ranges after scene updates and carries
them on visible commands; see [GPUScene submission](GPUScene.md).

Transforms, world bounds, primitive/batch IDs, custom numeric data, selected
LOD and view/pass state are collected separately. Updating these values does
not rebuild stable material inputs. See [material numeric data](../Materials/MaterialCustomData.md)
for the independent instance-data contract. The renderer may additionally retain the view-independent Section preparation
described below. Visibility results, final RHI bindings, PSOs and shadow-map
contents are not part of these input publications.

## Capture and update rules

`FStaticMeshBatchCaptureContext` belongs to one render preparation command.
Receiver collection and shadow cascades share it. No scene, material, geometry
or readiness mutations may occur between uses. A new command must create a fresh
context. Scene registration and geometry notifications capture asset geometry. Material
proxies resolve once per preparation context on the render thread. The
lookup table borrows both keys and values. Source batches and the default
slots cover this interval. Published inputs and prepared draw descriptions
retain their own selection for parallel work.
Views that select the same LOD of a primitive can retain the same immutable
admitted batch. Each view records its requested LOD and selects the section
facts for its pass.

Author LOD layout, section geometry and screen sizes before resource publication.
For live geometry replacement, retire the existing resources and publish through
`InitResources`. Publish an availability-only change through
`SetLODReady_RenderThread`. These paths invalidate occlusion feedback in
scenes using the render data. Live geometry must fit the primitive's published
bounds. Changes to those bounds follow the scene proxy publication path.

| Change | Next capture behavior |
| --- | --- |
| No input change | Reuse the publication and per-batch material references |
| Material publication on the same proxy, including inherited changes | Refresh the input owner when the resource, proxy or parameter record changes |
| Material shader or compilation state changes | Resubmit static meshes before command caching to reevaluate unified shadows |
| Material slot replacement | Resubmit the primitive’s static meshes with the new proxy |
| Missing material or out-of-range slot | Select the default proxy and its resource. Reject the section if the default is unavailable |
| LOD screen size, readiness, count, layout or geometry record replacement | Resubmit affected primitives when the resource change is published |
| Transform, bounds or custom numeric data | Capture fresh instance overlay; retain stable inputs |
| Explicit render-instance array installed | Remove retained batches and use dynamic collection |
| Resources released | Reset asset publication and release asset references through the existing retirement path |

Resource changes reach scene lists through render-data notifications. Section and binding changes must publish
a replacement immutable geometry record. Mutable edits to an already published
record are outside the geometry contract. LOD selection still runs separately
for each receiver/shadow view and preserves unavailable-LOD fallback.

## Stable Section preparation

For factories that opt into `SupportsCachingMeshDrawCommands`,
`FMeshDrawDescriptionCache` retains two immutable renderer-owned tables. One
stores binding compatibility and capabilities per submitted batch.
Receiver preparation checks Forward and GBuffer independently. A GBuffer-only
factory can supply deferred opaque draws without a Forward shader. Processor
admission and PSO collection use the selected pass's factory shader.
Shadow preparation
checks ShadowDepth support. The other stores the Section draw
descriptions for that batch and pass policy. A miss builds the selected table
lazily; warmed views select it without repeating per-section capability and
command-description lookups. Dynamic providers, render instances, derived
bindings and custom vertex factories retain the existing preparation path.

The table identity includes the immutable `FStaticMeshBatchInputs` owner and
pass policy: Full/Shadow preparation, raster mode and mirrored
winding. Each input owner identifies its geometry, binding, segment and material representation. LOD selection and readiness checks still run for each view;
tables contain no requested/selected LOD indices or visibility decisions.

| Dependency/change | Section preparation response |
| --- | --- |
| Material publication, slot replacement, fallback selection, geometry or LOD-policy/readiness replacement | New immutable input owner selects new tables; older captured tables remain immutable |
| Raster mode or determinant sign | Select a distinct policy table |
| Transform within the same winding, bounds, custom data, view matrices or shadow bias | Reuse stable tables; rebuild current instance/view overlay |
| Missing factory registration or unavailable binding | Do not retain a negative capability result; retry normal preparation |
| Material binding requires renderer-selected fallback | Keep the result frame-local; do not persist the fallback-dependent Section table |
| Device resources/service released | `Reset` clears description, capability and Section tables through the existing renderer release path |

Registered factory implementations are immutable for module lifetime and their
keys cannot be replaced. A future replaceable factory or scene-dependent shader
permutation must add its revision to the table dependencies or invalidate the
tables; it cannot silently reuse this contract.

Each published static mesh references exactly one geometry segment. Its
factory facts and pass description are scalar entries. For solid receivers,
collection checks the selected LOD, current material inputs, geometry,
binding, winding, bounds, custom values and transform. A matching entry uses
the retained mesh directly. The view owns its publication and snapshots the
current instance values. No batch recapture or resolved section array is
needed. Missing descriptions, unsupported factories and wireframe use normal
admission. Mixed views consume resolved batches in miss order.

After sorting, each view assigns material groups by proxy identity in final
draw order. No group index enters a persistent table or a primitive snapshot.
Only translucent sections compute a per-view sort center and depth.
View-dependent sorting, primitive IDs, final resource bindings and per-cascade
bias remain downstream. No scene/proxy pointer escapes into a table or job.

This follows the retained batch/pass-description separation and dependency
invalidation principles in [Epic's mesh drawing pipeline documentation](https://dev.epicgames.com/documentation/en-us/unreal-engine/mesh-drawing-pipeline-in-unreal-engine).
Durin builds selected tables lazily and retains strong resource owners; this is
not an implementation of UE's complete AddToScene command cache or shadow pass.

## Command-local Section resources

The scene owns published commands. Receiver and cascade preparation select
the current primitive's submitted mesh and pass before requesting
shaders or a pipeline layout. Eligible local StaticMesh draws use the exact
published geometry record and binding. The static draw interface records
eligibility for single-element meshes whose factory guarantees view-independent
inputs. Local opts in. Spline and unregistered factories use frame builds.
View-only providers stay frame-local. Water depth and shading select
independently. The [GBuffer layout](../Pipeline/GBuffer.md) is fixed for the device.

The renderer resolves material uniform groups before borrowing commands.
A single slot read identifies a direct command or its shared state bucket.
Only the pass selects the slot. Water depth and shading have independent
slots. Wireframe receivers take the frame path.
Publication validates the pipeline, factory and declaration. Selection
checks the live list and input without reconstructing the pass description.
For a cacheable batch, registered cached pass and supported view mode,
an empty slot contributes no draw. Pass rejection needs no separate bit.
A later material or scene update can publish commands for the affected
primitive even while it is hidden. Selection never requests a retry.
Overlapping cascades share the scene command without a second per-view
resource cache. Each keeps its own visibility, instance mapping and bias.

The render thread checks the live owner, list, mesh index, vertex input,
and material uniform readiness. Publication owns binding identity.
The render thread adds the borrowed command to the visible pass. The scene keeps commands immutable
through culling and parallel recording. Recording finishes before removal,
slot reuse or release. Only ineligible work queues a dynamic request.
Each published static segment selects one element. Multi-element
view batches use the [pass task and element mask](GPUScene.md) with
frame-local storage. A dynamic build never writes a persistent slot.
Scene changes drive republication. Scene update resets the
storage when renderer resources change and RHI release clears its entries.
Sky capture can precede the main view after invalidation. It acquires the
current scene storage once before preparing all six faces. Empty slots use
frame builds until scene update republishes the commands. Draw binding
does not reject a whole view because the previous storage was stale.
A prepared draw cannot survive device teardown.

## Primitive transforms and command-local instance validation

The render-thread primitive proxy owns its local-to-world matrix. On a matrix
change it computes the inverse, normal matrix and determinant. Ordinary static
batches capture these values with the admitted batch. A subsequent proxy update
cannot change an earlier capture. Instance and custom batches may supply their
own matrices and validate them through the command-local cache.

`FStaticMeshPreparationCache` owns an `FMeshBatchValidationCache` shared by
collector admission and transform preparation for the receiver and cascades.
It is used serially on the render thread and discarded with the preparation
command. Worker snapshots copy the resolved transform; they never access the
mutable cache. Standalone collectors can omit the cache and retain direct checks.

Entries use a command-local hash table keyed by primitive and batch IDs; key
equality resolves hash collisions. Entries are never consumed in table order.
Node storage preserves references to resolved transforms when the table grows.
Every use compares the current matrix, bounds and custom numeric data against
the cached values; changed values are checked again, including transitions into
and out of invalid states. Only the custom-data float arrays use byte comparisons,
without comparing structure padding. Bounds and matrices use component value
equality. Inversion,
normal-matrix preparation, determinant and numeric-validity results can therefore
be reused across views without trusting a provider-supplied validation flag.
Admission requires a finite invertible double matrix; rendering separately
requires a finite linear determinant and representable normal matrix.

Purpose masks, publication/geometry/binding coherence, nonempty elements, IDs,
LOD ranges, current factory/layout keys, duplicate batches and dynamic element
validation still run for each submission. LOD selection, readiness, visibility,
material/resource resolution, sorting and shadow bias remain view/submission
dependent. This cache does not relax publication capture/update lifetime rules
or retain instance facts across commands or frames.

## Lifetime

Collection and worker inputs retain geometry, selected material resources,
proxies, bindings and RHI inputs. Reference ownership guarantees lifetime.
The render thread must finish workers before changing the installed map,
properties or proxy bindings. A later submission resolves the current state.
Frame-local uniform groups use proxy identity so that instances sharing a
resource keep their own bindings.
No asset or scene-proxy pointer is retained in a published batch. Persistent
renderer tables also retain these owners until eviction or service reset. Each table cache trims unused entries above 512 while retaining the
current submission working set. Owners retire after the last frame/cache
reference releases them, using existing RHI lifetime rules; publication does not
introduce a device wait. Capture contexts must be
destroyed before render-thread/device teardown and must never be reused after
scene updates or proxy removal.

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

The follow-up against baseline `e6ee124a0` shares command-local instance checks
between collection and transform preparation. A temporary reference comparison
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

# Instanced Static Mesh Data Pipeline Plan

Summary: Separate ISM authoring, change tracking and render storage so custom data edits touch only the affected instances.

Last reviewed: 2026-12-20

Status: Completed
Completed: 2026-12-20

## Current Status

Stage 4 completed the ISM migration on 2026-12-20. One publication gathers
the final values of the touched rows per component. A structural change
supersedes those patches. The
[publication contract](../Runtime/Rendering/Scene/SceneRepresentation.md#deferred-instance-publication)
separates submitting component data from waiting on render commands.

### Deferred publication and UE alignment

UE 5.8 calls `UWorld::SendAllEndOfFrameUpdates` before rendering view families
and explicit scene captures. `RenderCore/Private/RenderingThread.cpp` waits
for submitted work without publishing components. Durin follows the same
ordering at view family, sky lighting and picking submission. Direct callers
publish before enqueuing a proxy read. No RenderCore hook or global scan.

Durin places the game-thread set on the scene. During
[PIE startup](../../Engine/Source/Editor/DurinEd/Private/Editor/EditorEngine.cpp)
the play world initializes with the main scene and activates its level before
the editor world suspends its own. A unique reverse world pointer would be
ambiguous during this overlap and on failed startup. Revisit world ownership
when PIE uses a separate scene or an exclusive handoff. The current
[scene switch](../../Engine/Source/Runtime/Engine/Private/Engine/WorldCore.cpp)
unregisters components before rebinding them. Cancellation and fresh proxy
construction cover scene changes without keeping old component data alive.

### Stage 4 measurements

Compared `16e1b95eb` against that revision plus Stage 4 on MSVC
Win64-Debug-DurinEditor. Repeat the [recording fixture](#baseline-and-reproduction)
with the same unregistered component routed to the matching scene and ID.
Include `SendAllEndOfFrameUpdates()` once after the writes and before graph
execution. Raw samples are local under `Build/ISM3/run1..3.csv` and
`Build/ISM4/run1..9.csv` with temporary sources in the same directories.
Stage 4 includes all nine fresh processes because the first three varied
substantially. Each pair shows Stage 3 → Stage 4 medians without subtracting idle.

| Workload | 1 row µs | 4096 rows µs | 4096 rows CRT allocations | 4096 rows commands | Proxy patches at 4096 | Upload bytes at 4096 in both |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Idle | 150 → 166 | 162 → 248 | 204 → 204 | 0 → 0 | 0 → 0 | 0 |
| One change | 367 → 419 | 403 → 567 | 420 → 429 | 1 → 1 | 1 → 1 | 128 |
| Same value | 146 → 138 | 143 → 195 | 204 → 204 | 0 → 0 | 0 → 0 | 0 |
| 100 writes to one ID | 692 → 523 | 704 → 585 | 597 → 407 | 100 → 1 | 100 → 1 | 128 |
| 100 distinct IDs | — | 818 → 818 | 597 → 431 | 100 → 1 | 100 → 100 | 12,800 |
| Reverse | 140 → 148 | 65,341 → 66,968 | 12,521 → 12,528 | 1 → 1 | 0 → 0 | 0 |
| Replace | 388 → 411 | 67,555 → 69,147 | 12,758 → 12,765 | 1 → 1 | 0 → 0 | 524,288 |

All runs agree on structural work. Custom edits still avoid full copies,
validation passes, sorts, bounds walks, mirror refreshes and transform packing.
Store attempts match proxy patches. The membership bitmap and sparse list
reduced allocations for 100 distinct IDs from 521 in the initial hash-set
experiment to 431. The single edit pays for tracking and an owning batch.
Idle varied from 163 to 629 µs at 4096 rows. Debug elapsed times include the
fixture, process-wide CRT allocation hook and flush. The reliable gains are
fewer submissions and less repeated work. No general frame-time gain is implied.

### Stage 4 validation

The temporary probe was removed. The following selections passed on the
uninstrumented sources. Local receipts are under `Build/ISM4/`.

- `WorldTests` covers immediate component reads, repeated and distinct writes,
  structural supersession, repeated publication and scene detach before GC.
  `LevelMutationTests`, `CookedMeshLoadingTests`, `EditorHostToolTests` and
  `GPUSceneVulkanTests` passed as whole targets.
- `StaticMeshRenderPreparationVulkanTests` ran
  `FInstancedLevelTests.ReopensSandboxInstancesAndDrawsFromAuthoredCameras`.
  A wait alone preserved the previous proxy. Explicit publication, view
  submission and sky update exposed edits. One 128-byte upload preserved the
  offset and occlusion revision. Re-registration read the latest authored row.
- `RendererSceneContractTests` ran `FGPUSceneTests.*` and `MaterialCompilerTests`
  ran `FMaterialCustomDataTests.*`. The Stage 3 material rendering and
  directional shadow Vulkan cases below passed again with the batch protocol.
- `ViewportTests FViewportPickingContractTests.*` passed. The broader viewport
  run passed 172/175. The same resource count failures in
  `CreationAndResizeRunAfterEarlierRenderUploads` and
  `RenderThreadCallerDoesNotWaitOnItself` and the projection mismatch in
  `ProjectsAndBuildsRayFromSceneView` reproduced with all code restored to
  `16e1b95eb` (see `consumers.log` and `viewport-stage3.log`). These cases do
  not exercise ISM publication. Stage 4 sources were restored byte-for-byte.

### Stage 3 incremental update evidence

Stage 3 published each change immediately, using one stable ID and its
final bank. Stage 4 replaces that alternative with a batch.

Tested `6918b3f69` plus Stage 3 changes with MSVC Win64-Debug-DurinEditor.
Local logs and raw samples are under ignored `Build/ISM3/`. All selections passed.

| Target | Selection and result |
| --- | --- |
| RendererSceneContractTests | `FGPUSceneTests.*` (44 cases), including edits before add, invalid and identical input, replacement before and after edits, generation reuse and retry after rejected graph |
| StaticMeshRenderPreparationVulkanTests | `FInstancedLevelTests.ReopensSandboxInstancesAndDrawsFromAuthoredCameras` on a registered 64-row component. Changed channel 31 uploaded one 128-byte range, preserved offset and occlusion revision, advanced the hit revision and left the next draw clean. Re-registration observed edits made while unregistered. |
| MaterialRenderingVulkanTests | `FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping` changed opaque tint, matched grouped and individual pixels and updated masked depth and shadow output |
| GPUSceneVulkanTests | Whole target, rejected submission followed by successful retry and device readback |
| DirectionalShadowBaselineVulkanTests | `FDirectionalShadowBaselineVulkanTests.ConsumesReadyMainViewOcclusionAndKeepsShadowCasters` |
| MaterialCompilerTests | `FMaterialCustomDataTests.*` |
| CookedMeshLoadingTests, LevelMutationTests, EditorHostToolTests, WorldTests | Whole targets with the unified Scene interface |

The temporary probe was removed and all five instrumented files restored
byte-for-byte. The GPUScene suite, final registered fixture and component
consumers passed after restoration. Other passing Vulkan results used the
same uninstrumented sources before the probe.

Repeat the [Stage 0 workload](#baseline-and-reproduction) in three fresh
processes. The unregistered fixture routes `FlushChanges` to the recording
scene and matching component ID in place of the registration check. Stage 0
forwarded changed snapshots by pointer comparison. Both include the setter,
scene commands, one graph execution and flush. Compare `run1.csv` through
`run3.csv` under `Build/ISM0/` and `Build/ISM3/`. Stage 3 keeps the temporary
sources as `probe0.cpp` through `probe4.cpp` and `Probe.h`. Each pair below
is **Stage 0 → Stage 3**. Values are medians without idle subtraction.

| Workload | 1 row µs | 4096 rows µs | 4096 rows CRT allocations | 4096 rows upload bytes in both |
| --- | ---: | ---: | ---: | ---: |
| Idle | 178 → 150 | 218 → 162 | 204 → 204 | 0 |
| One change | 561 → 367 | 90,735 → 403 | 20,949 → 420 | 128 |
| Same value | 154 → 146 | 12,769 → 143 | 4,311 → 204 | 0 |
| 100 writes to one ID | 2,598 → 692 | 3,190,088 → 704 | 2,053,020 → 597 | 128 |
| 100 distinct IDs | — | 3,222,611 → 818 | 2,053,002 → 597 | 12,800 |
| Reverse | 149 → 140 | 88,710 → 65,341 | 20,733 → 12,521 | 0 |
| Replace | 447 → 388 | 93,470 → 67,555 | 20,970 → 12,758 | 524,288 |

Structural counts agreed across runs. All custom workloads recorded zero
whole-array exports, validations, full packets, reflected array rebuilds,
proxy rebuilds, instance sorts, bounds visits, full mirror refreshes and
packed transforms. At 4096 rows one change previously reconstructed 20,480
rows, sorted twice and packed 4096 transforms. Reverse and replace still
trigger one sort and 4096 bounds visits and packs each. The two bursts each
issued 100 commands, 100 proxy patches and 100 payload store attempts.
Only one upload range survived in either case. Debug CRT hooks and fixture
overhead limit timing conclusions. These numbers do not measure frame time.

### Full publication evidence

The move-only full update is the replacement alternative. The proxy
adopts its storage and builds one index for winding runs and GPU packing.
No reader needs a second proxy row store or an independently sorted GPUScene
input. The [runtime contract](../Runtime/Rendering/Scene/GPUScene.md#scope-and-ownership)
describes admission and synchronous borrowing.

Stage 2 evidence on `fca36cb91` plus this stage's changes, MSVC
Win64-Debug-DurinEditor. These selections passed.

| Target | Selection and evidence |
| --- | --- |
| RendererSceneContractTests | `FGPUSceneTests.*` (43 cases), including independent input rejection, writable source isolation, stable offsets, zero reorder upload, clear, removal and wrong proxy type |
| MaterialCompilerTests | `FMaterialCustomDataTests.*` for authoring and transaction behavior |
| WorldTests, LevelMutationTests, EditorHostToolTests, CookedMeshLoadingTests | Whole targets, covering existing by-value Scene doubles with the new move-only type |
| GPUSceneVulkanTests | Whole target, device readback and buffer growth |
| StaticMeshRenderPreparationVulkanTests | `FInstancedLevelTests.ReopensSandboxInstancesAndDrawsFromAuthoredCameras` |
| MaterialRenderingVulkanTests | `FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping` for fallback draws, sparse IDs and mixed winding |
| DirectionalShadowBaselineVulkanTests | `FDirectionalShadowBaselineVulkanTests.ConsumesReadyMainViewOcclusionAndKeepsShadowCasters` for replacement bounds and shadows |
| VolumetricCloudSceneVulkanTests | `FVolumetricCloudSceneVulkanTests.GPUCullingMatchesDirectAttachmentsOffscreen` for the shared scene fixture |

Local logs are in `Build/ISM0/s2-*.log`. A temporary trace in
`FGPUSceneTests.InstancedProxyUpdatesPreserveTypedAndEmptySnapshots`
recorded row count and data address at packet creation, index sort and GPU
refresh. Each of three accepted nonempty replacements sorted once and kept
the same row address through all three points. Neither rejected target reached
the sort. See `s2-trace-ctest.log`. The trace was removed, both sources
restored byte-for-byte and rebuilt, and the 43 cases passed again. Other
selections used the same uninstrumented inputs. Metal fixture calls were
migrated but cannot be built or run on this Windows host.

### Component ownership evidence

The component keeps only authored rows and a private ID lookup.
Following UE's ordered removal,
erasing a row repairs the shifted suffix. No second index-to-ID table is
needed because the rows already carry IDs. Replacements and archive loads
rebuild the lookup during validation. Explicit exports own their data.

Invalid and unchanged edits stop before publication. ISM updates no longer
reset the scene draw-description cache, rebuild static batches or mark an
unchanged component transform dirty. At Stage 1 all registered changes still
exported full rows and refreshed bounds.

Stage 1 evidence on `48c8edb3c` plus this stage's changes, MSVC
Win64-Debug-DurinEditor. All four selections passed. The final change to
the level fixture was retested separately and left the other inputs unchanged.

| Target | Selection | Coverage |
| --- | --- | --- |
| MaterialCompilerTests | `FMaterialCustomDataTests.*` | Atomic edits, dirty state, retained exports, order, transaction round trip and malformed archive rollback |
| RendererSceneContractTests | `FGPUSceneTests.*` | Recording RHI, scene lifecycle, stable IDs and upload behavior |
| StaticMeshRenderPreparationVulkanTests | `FInstancedLevelTests.ReopensSandboxInstancesAndDrawsFromAuthoredCameras` | Sandbox asset load, old and recreated proxies, registered no-op and changed writes, direct and culled views |
| MaterialRenderingVulkanTests | `FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping` | Repeated draws, layout changes, individual and grouped paths |

Local logs in `Build/ISM0/` are `component.log`, `scene.log`, `registered.log`
and `draw.log`. Interactive editor picking remains a later integration check.

### Original baseline

The measurements and contract review below apply to `1b8a430e5`. After removing instrumentation, the original
`RendererSceneContractTests` cases `FGPUSceneTests.ReorderIsFreeAndSingleInstancePayloadIsOnePatch`
and `FGPUSceneTests.InstancedProxyUpdatesPreserveTypedAndEmptySnapshots` passed
on Win64-Debug-DurinEditor.

Source review at `5d92e3fd9` traced a changed float on a registered ISM through
[the component](../../Engine/Source/Runtime/Engine/Private/Components/InstancedStaticMeshComponent.cpp),
[Scene](../../Engine/Source/Runtime/Renderer/Private/Scene.cpp),
[the proxy](../../Engine/Source/Runtime/Engine/Private/Rendering/InstancedStaticMeshSceneProxy.cpp)
and [GPUScene](../../Engine/Source/Runtime/Renderer/Private/GPUScene.cpp).
The original setter copied the array, republished it and rebuilt reflected
records. Three boundaries validated all transforms. The proxy sorted indices
and built winding runs. Scene refreshed bounds and invalidated drawing state.
GPUScene copied and sorted records again during refresh and packed every
transform. Multiple commands could share a GPUScene refresh.

[GPUSceneTests](../../Engine/Tests/Native/EngineTests/Private/GPUSceneTests.cpp)
already checks one payload upload in
`ReorderIsFreeAndSingleInstancePayloadIsOnePatch` using a replacement snapshot.
That test cannot detect the CPU work above.

## Goal

Keep authored order, stable identity and the existing asset format. A custom
data edit should cost one ID lookup per owner and fixed-size work per changed
instance. Full replacement remains the common path for load, add/remove,
reorder, transform replacement and proxy creation. Keep it cheap to reason
about even if it remains linear plus one sort.

### UE 5.8 comparison and selected ownership

Reference paths below are relative to UE `Engine/Source/Runtime/Engine`.

| UE reference | Durin decision | Work displaced |
| --- | --- | --- |
| `Private/InstancedStaticMesh.cpp`, `SetCustomDataValue` and `BuildComponentInstanceData` | Keep reflected `PerInstanceData` authoritative. Convert one edited row or build a full render input on demand. | Permanent component render mirror and full reverse conversion on each edit. |
| `Private/InstancedStaticMesh/ISMInstanceDataManager.cpp`, `CustomDataChanged` and `FlushChanges` | Use a component-owned `FPrimitiveInstanceDataManager` for stable ID lookup and collecting changes. Reuse Durin's `FPrimitiveInstanceId`. | Repeated ID searches and per-setter publication policy. |
| `Public/InstancedStaticMesh/InstanceAttributeTracker.h` and `ISMInstanceUpdateChangeSet.h` | Send one owning `FInstanceUpdateChangeSet` containing either a validated replacement or a list of stable IDs with final `FPrimitiveCustomData`. Track touched authored indices between publications. | Parallel Scene APIs, per-channel tracking and ambiguous combinations of flags. |
| `Private/InstancedStaticMesh/ISMInstanceDataSceneProxy.cpp`, custom data scatter | Give one render-thread owner the instance rows and their mapping. Let the mesh proxy collect draws from those rows. | Mirrored proxy arrays and independent sorting in GPUScene. |
| `Private/Components/ActorComponent.cpp`, `MarkRenderInstancesDirty` and `SendRenderInstanceData_Concurrent` | Separate recording from submission. Publish before render consumption and cancel on unregister. | Repeated commands for edits that can be observed together. |

UE can force full updates for untracked state or material usage changes.
Its `SendRenderInstanceData_Concurrent` can still call `UpdateBounds` after
`FlushChanges`. Durin's current aggregate bounds depend on mesh bounds and
transforms. Revisit that dependency if instance channels drive displacement.

Keep the tracker as fields in the manager and the render owner as a value
inside the ISM proxy. Extract shared classes only when another consumer needs
them. No legacy buffers, HISM remapping, Nanite branches, asynchronous task
graph, new shader layout or generic attribute framework. A second incremental
attribute needs a real caller and its own invalidation rules.

## Implementation Stages

### Stage 0: Establish observable contracts and baseline

Completed against the original implementation before changing APIs.

- [x] Search Engine, Sandbox and RoadWeaver source and tests from
  `Durin.dworkspace` for snapshot readers, direct Scene/proxy inputs, reflected
  writes and consumers retaining scene data beyond collection. Record required
  lifetimes, including render commands, prepared batches and editor undo/load.
  Check [custom data](../Runtime/Rendering/Materials/MaterialCustomData.md)
  and [GPUScene](../Runtime/Rendering/Scene/GPUScene.md) against those callers.
- [x] Identify which preparation, hit testing and occlusion results depend on
  channel values. Trace grouped opaque draws and individual fallback draws.
  Record the earliest required observation point for each scene submission,
  including editor views, captures and explicit flushes.
- [x] Capture CPU work for 1 and 4096 instances after initial upload. Change
  one float in the last authored row, repeat an identical write, then write
  100 times to one ID and to distinct IDs where available. Include a reorder
  and full replacement as controls. Record allocations, copied rows, validation,
  sorts, bounds visits, render commands, packed rows and GPU upload ranges.
  Use temporary instrumentation or profiler traces.
- [x] Exit when the baseline is reproducible and the plan records which readers
  require owned copies, which invalidations survive and where edits become visible.

#### Baseline and reproduction

Three fresh runs of temporary `RendererSceneContractTests` case
`FGPUSceneTests.ISMProbe`, MSVC Win64-Debug-DurinEditor, recording test RHI.
Use `FGPUSceneTests::Run` after initial upload and once after each row below.
Create identity transforms, IDs 1 through N, unit box from -1 to 1, channel
zero initially 1, remaining channels zero. Use a real unregistered component
and a matching ISM proxy added by the fixture. Forward each changed snapshot
to Scene immediately by pointer comparison. This models the registered
handoff without measuring registration, material drawing or device time.

Run in table order without resetting values. Set the last row to 2 twice,
then 3 through 102 on that ID. Where available, write 200 to IDs N down to
N-99. Reverse the current array, then replace all channel-zero values with
300. Prepare replacement inputs outside the sample. Each cell pair is
**1 / 4096 instances**. Counts agreed across runs. Times and allocation
counts are medians including the fixture and flush, with no idle subtraction.

| Workload | CRT allocation calls | Elapsed µs | ISM commands | Upload ranges × bytes per range |
| --- | ---: | ---: | ---: | ---: |
| Idle | 204 / 204 | 178 / 218 | 0 / 0 | 0 / 0 |
| One change | 463 / 20,949 | 561 / 90,735 | 1 / 1 | 1 × 128 / 1 × 128 |
| Same value | 211 / 4,311 | 154 / 12,769 | 0 / 0 | 0 / 0 |
| 100 writes to one ID | 4,069 / 2,053,020 | 2,598 / 3,190,088 | 100 / 100 | 1 × 128 / 1 × 128 |
| 100 distinct IDs | — / 2,053,002 | — / 3,222,611 | — / 100 | — / 1 × 12,800 |
| Reverse | 209 / 20,733 | 149 / 88,710 | 0 / 1 | 0 / 0 |
| Replace | 447 / 20,970 | 447 / 93,470 | 1 / 1 | 1 × 128 / 1 × 524,288 |

Local evidence in ignored `Build/ISM0/` includes `run1.csv` through `run3.csv`,
`instrument.patch`, its companion `Probe.h` and test logs. The patch uses
this checkout's absolute path. Count process-wide non-CRT-block allocations
and reallocations with the debug CRT hook. Debug heap, hook and scheduling
costs make elapsed times diagnostic only. Compare structural work first.

For these valid fixed-size inputs multiply each observed whole-array pass
by N to obtain row visits. Each setter copies one candidate and validates N
rows even on equality. Direct replacement validates N without that copy.
For each emitted command, publication copies N, reflection rebuilds N, Scene
and proxy each validate N, the proxy materializes N scene rows, sorts once
and visits N bounds. Each nonempty command group triggers one GPUScene copy
of N, one additional sort, ID/channel checks and N packed rows. Thus 100
changes at 4096 produce 1,228,800 full-validator row visits, 101 sorts,
409,600 aggregate bounds visits and 4096 packed rows. GPU packing also
transforms each row's box. One changed float copies or reconstructs 20,480
rows across the five stores before packing. The upload result hides this work.

#### Deletion review

| When | Simplification and surviving guarantee |
| --- | --- |
| Before changing storage | Find the ID first. Apply `FPrimitiveCustomData::Set` to a local row and compare it before copying the array. Unknown IDs, invalid ranges, nonfinite inputs and identical values need no candidate or whole-set validation. Preserve false on invalid input and true on equality. |
| Before changing storage | Drop redundant null branches on the component's private `RenderInstances` after confirming construction and all assignments create non-null owners. Keep the separate Scene/proxy null-as-empty contract. Reuse `FPrimitiveSceneTransform::Determinant` instead of evaluating it twice while building runs. Its float-normal validity test is stricter than double-precision admission. |
| Existing ISM updates | Remove `AddStaticMeshes` and `RequestStaticMeshUpdate` from the instance update command for dynamic-only ISM proxies. `DrawStaticElements` emits nothing, participation is unchanged and requests return on null static lists. Recheck derived proxies and preserve initial registration and material changes. |
| Existing ISM updates | Remove the scene-wide `InvalidateMeshPreparation` for instance-only changes. The [description cache](../../Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderPreparation.cpp) holds geometry/material templates and retained static sections. ISM collects fresh dynamic batches. Test warm-cache fallback and grouped draws, including reorder. |
| After ownership changes | Eliminate full equality scans on local writes, mirror conversion, duplicate validation and the second sort. Keep full replacement equality, input admission and independent producer checks until their guarantees have owners. |
| After isolating custom edits | Skip winding, bounds and transform work. `RefreshBounds` currently calls `SetTransform` with the same matrix and schedules Transform in addition to InstanceData. For structural edits update local/world bounds and request instance refresh once. Keep real transform changes separate. |

#### Readers, invalidation and ordering

- Engine, Sandbox and RoadWeaver searches found external component snapshot
  reads only in `MaterialCompilerTests` (retained old values and pointer identity
  on rejection) and `StaticMeshRenderPreparationVulkanTests` (immediate bounds
  inspection). Export an owned copy for retained reads. Avoid adding a general
  snapshot cache. No project-specific direct reflected writes were found.
  [Transaction restore](../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionSerialization.cpp)
  calls object serialization. Load and undo must rebuild lookup and publish
  validated state without dirtying the package. Preserve trimmed channels,
  authored order, empty ISM and ordinary mesh implicit-instance semantics.
- Scene test doubles, direct Scene updates in GPUScene and material tests,
  and direct proxy construction in rendering and shadow fixtures bypass the
  component. `GPUSceneTests` passes a mutable shared vector. A const view
  cannot freeze that alias. Own queued data, resolve live ID and proxy type at
  execution, and retain validation until writable aliases are excluded.
  GPUScene refresh is the only production reader of the proxy's scene buffer.
  It reads synchronously. Prepared work retains shared runs and copied values,
  so replace runs on structural edits and keep prior submissions independent.
- Grouped opaque draws resolve stable runs against GPUScene. Fallback batches
  copy instance channels into prepared primitives, dynamic data and uniforms.
  Update both sources before collection. The submission-local validation cache
  checks exact values. Keep hit-map revision changes because [masked hit shaders](../../Engine/Shaders/Slang/Material/SurfacePasses.slang)
  can discard pixels using channel-dependent opacity. For custom-only updates
  stable opaque depth is unchanged and [occlusion](../../Engine/Source/Runtime/Renderer/Private/Renderers/SceneOcclusion.cpp)
  rejects untrusted depth ranges. Skip the occlusion revision only while these
  guarantees hold. Structural changes still invalidate occlusion.
- Component reads observe the edit on return. Preserve render queue order
  before the next [view family](../../Engine/Source/Runtime/Engine/Private/SceneViewFamily.cpp)
  including editor viewports and thumbnail targets, before sky capture
  (`CaptureSkyMeshes`), and before [picking](../../Engine/Source/Editor/LevelEditor/Private/Viewport/ViewportPickingService.cpp)
  queues its synchronous read. Stage 0 direct reads relied on immediate enqueue.
  Stage 4 requires explicit publication before queuing such reads. GPU upload occurs at the next GPUScene update.
  A single end-of-tick boundary cannot cover all these readers. Stages 0–3
  submitted immediately. Stage 4 publishes at the consumption boundaries.

### Stage 1: Make the component the sole authoring owner

Requires Stage 0. Keep the existing full publication path working during migration.

- [x] Retain the reflected ID, matrix columns and trimmed custom float vector.
  Preserve zero extension to 32 channels, trailing-zero trimming and existing
  asset round trips. Convert only the selected row for a custom edit. Check
  range and finite values before mutation. No-op writes succeed without dirtying
  the package or scheduling work. Preserve package dirtying for actual edits.
- [x] Build the manager's ID-to-authored-index lookup while validating a full
  input. Use insertion to reject duplicates. Check count, nonzero IDs, finite
  channels and invertible affine transforms once. Commit data and lookup
  together after success. Rebuild on load and replacement. Repair shifted
  indices on ordered removal.
  Reject malformed archives through the archive error path.
- [x] Remove the component's stored `RenderInstances` and candidate copy.
  Replace historical snapshot reads with explicit owned export where needed.
  Migrate [snapshot tests](../../Engine/Tests/Native/EngineTests/Private/Materials/MaterialCompilerTests.cpp)
  to check retained values and unchanged state on failure. Retire pointer
  identity assertions only after checking consumers. Keep full transfer data
  independently owned across threads.
- [x] Exit when invalid input leaves the last accepted component and pending
  changes intact, reorder/remove preserve associations, and save/load plus
  proxy recreation reproduce the latest values without a persistent mirror.

### Stage 2: Consolidate full publication and render storage

Requires Stage 1. Establish one correct rebuild path before introducing patches.

- [x] Route creation and full updates through the same validated, owning
  replacement representation. Restrict construction and mutable aliases.
  Migrate direct callers and Scene test doubles before removing repeated
  checks. A const shared pointer alone cannot establish input validity.
  Keep validation for independent untrusted producers.
- [x] Let the render owner build stable-ID order once. Retain authored traversal
  where drawing requires it using indices into one row store. Derive winding
  runs, representatives and aggregate bounds on rebuild. Let GPUScene consume
  ordered ISM rows directly. Preserve independent producer handling, empty ISM
  and the ordinary static mesh's implicit instance.
- [x] Replace immutable buffer sharing only where Stage 0 proves synchronous
  render-thread consumption. Copy required values into deferred work before
  mutation. Never edit a published immutable snapshot through another alias.
- [x] Exit when grouped and fallback rendering agree after mixed winding,
  sparse IDs, reorder, clear and replacement. Verify one ISM sort, stable GPU
  offsets on reorder and safe handling of removed or wrong-type proxies.

### Stage 3: Apply custom data changes end to end

Requires Stage 2. Deliver the P1 fix independently of frame scheduling.

- [x] Make `FlushChanges` emit the full replacement or changed rows through
  one Scene operation. Start with immediate submission. Resolve the live
  component ID and proxy on execution. Preserve ordering across removal,
  ID reuse and proxy recreation. A replacement supersedes older pending edits
  and includes later writes when gathered. Never apply a stale row to a new owner.
- [x] Patch the render owner's row by stable ID. Invalidate only the channel
  consumers identified in Stage 0. Keep fallback batch values current. Skip
  winding, bounds, static mesh reconstruction and geometry-only revisions for
  pure custom edits. Cover both draw paths with changed-value tests.
- [x] Reuse `FGPUScene::FindInstanceId`, `Store` and `PayloadDirty` at a safe
  GPUScene update point. Respect pending uploads and primitive generations.
  When an add, relocation or full refresh is pending, consume the latest
  proxy rows in that refresh. Never write an old physical offset or drop a
  pending change on upload retry. Remove the old ISM snapshot update entry.
- [x] Exit when a registered component edit at steady capacity uploads one
  128-byte payload range, preserves offsets, produces no transform or primitive
  upload and leaves the next unchanged frame clean. Repeat Stage 0 traces.
  Require zero full copies, whole-set validations, sorts, transform packing
  and bounds walks for a custom-only edit. Test invalid, identical, mixed
  replacement/edit, unregister and re-register sequences.

### Stage 4: Defer instance publication until render consumption

Requires Stage 3. Follow UE's separation of component publication and render
thread synchronization. Reuse the scene shared by the game-thread readers.

- [x] Coalesce changed rows per component, gather final values once and let
  structural edits supersede pending patches. Cancel on unregister or rebuild.
- [x] Publish before view families, captures, picking and direct proxy reads.
  Waiting on render commands alone does not publish component state.
- [x] Compare Stage 3 traces. Verify one submission for 100 writes to one ID
  and 100 distinct IDs, edit then remove, explicit publication and teardown.
- [x] Remove transitional adapters, obsolete snapshot checks and duplicate
  data owners. Update the linked runtime contracts to match actual ownership,
  timing and invalidation. Record before/after results and the batching decision.
- [x] Exit when the final gates below pass and every retained lookup, copy and
  invalidation has an identified consumer.

## Validation and evidence

Follow [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
guidance. At each stage cover changed owners and affected consumers across
the workspace. Include component persistence, world lifetime, Scene test
doubles, GPUScene updates and Vulkan grouped/fallback rendering in the final
coverage. Check public behavior in permanent tests. Keep CPU work counts in
the comparison traces so refactoring private helpers remains possible.

Record tested revision, target and case selection, preset, backend, workload,
sample locations and outstanding risks in Current Status. Keep raw traces under
`Build/` or in CI artifacts. Apply [result reuse](../Agents/Testing.md#choose-execution)
to unchanged inputs and validate changed documentation and plan lifecycle.

# PSO Precache Throughput Plan

Summary: Align graphics and compute PSO ownership, caches and lifetimes with UE 5.8 before qualifying throughput.

Last reviewed: 2026-12-26

Status: Active
Completed:

## Current Status

**Next: Stage 10, rebaseline, optimize measured costs and close.**
[Stage 9](#stage-9-architecture-acceptance) passed the architecture gate.
No performance experiments have started.
[Stage 8](#stage-8-vulkan-graphics-residency) separated live graphics
objects from native residency and pinned each recorded generation.
[Stage 7](#stage-7-engine-submission-and-ownership) centralized batch
submission and anchored coverage to the accepted material.
[Stage 6](#stage-6-cache-separation) separated request history from bindable
runtime states. [Stage 5](#stage-5-compilation-ownership) owns their shared
pending work. The [Stage 4 audit](#stage-4-baseline-audit) describes the
pre-migration tree.
The original Stage 4 (4C) is superseded.

Keep the completed work as [historical evidence](#historical-evidence).
The old Stage 1 exclusive-lane check and the old 4C integration, attribution
and timing gates continue in Stages 9–10. Do not start hash reuse, queue
selection, parallel creation or other throughput experiments before Stage 9
passes. Earlier changes may collect deterministic counts for correctness.
Before each stage read the [source comparison](#ue-58-source-comparison)
and [lifetime model](#lifetime-and-acceptance-model). Record any change to
the selected ownership or release rules here before implementing it.

## Goal

A component can finish preparation, release its request and draw later,
even after the backend drops the native pipeline. At each transition we
must be able to identify who owns the result, who may wait, what survives
eviction and what must be recreated. A runtime hit must work without a
material request. A completed precache alone cannot authorize binding.

Cover graphics and compute from collection through device shutdown. Keep
Engine responsible for material policy and generic batch submission,
Renderer for pass descriptions and draw inputs, RHI for device-local request
history, runtime states and compilation, and VulkanRHI for backend objects,
native residency and driver data. Lower layers never depend on materials or
mesh passes. Keep existing mesh draw IDs, state buckets and validation records
independent of the executable caches.

## UE 5.8 source comparison

Reference checkout: UE 5.8.2 CL 56702186, verified in
`D:/Programs/UE_5.8/Engine/Build/Build.version`. Paths below start at
`Engine/Source/Runtime` in each tree. Line numbers refer to that UE build.
Compare behavior at the named functions when the source revision changes.

### Collection and submission

| UE source and behavior | Durin baseline and selected change |
| --- | --- |
| `Engine/Private/Components/PrimitiveComponent.cpp:5407–5447` gathers material parameters, request IDs and compile events for component publication. | Preserve the [component and material publication rules](../Runtime/Rendering/Pipeline/LoadPreparation.md#automatic-component-collection-and-proxy-publication). Components observe material work and never own native PSOs. |
| `Engine/Private/PSOPrecacheMaterial.cpp:197–278,370–457,543–565,792–915` rechecks requests, tracks lifecycle and request IDs, boosts work and releases cached requests. Collection can run as a task. | Keep Durin's game-thread admission, independently cancelable observers and render-thread pump. Recheck generation after collection and reject stale callbacks. Do not move shader access across threads as part of this change. |
| `Engine/Private/Materials/MaterialShader.cpp:3462–3519` dispatches registered collectors. `Renderer/Private/BasePassRendering.cpp:2345` builds pass-specific descriptions. `Renderer/Private/MeshPassProcessor.cpp:1554` acquires the runtime state for a draw. | Keep collector registration and pass selection shared with drawing. Compare collected and final draw initializers after target application. Renderer supplies descriptions, never a second precache database. |
| `Engine/Private/PSOPrecache.cpp:230–278` submits graphics and compute, records validation and adds unique valid required results. | Engine now submits batches in `PSOPrecache.cpp`. Preserve required-first ordering, per-description diagnostics and explicit required rejection. Deduplicate waits without losing release obligations. |

### RHI caches and execution

UE references here are in `RHI/Private/PipelineStateCache.cpp`.

| UE path | Durin baseline and selected change |
| --- | --- |
| `TryAddNewState` (2559), initializer hashes (3340, 3362), public precache entry (5032). Separate graphics and compute precache tables recheck under a write lock and return request information. | Before Stage 6 `Precache*` returned a bindable wrapper. Return a typed request ID, observable outcome and completion information instead. One device-local record per precache identity survives the last caller as specified below. |
| `ReleasePrecachedPSO` (2796), query and mark used (2870), `PrecacheFinished` (2927), `ProcessDelayedCleanup` (2997), frame processing (4086). Policy controls retention. Cleanup can release the pipeline while preserving the recorded result. | Separate result history, outstanding work, explicit retention and first use. Default to releasing temporary ownership after completion. Support explicit retention until balanced release and deferred cleanup. Backend residency remains independent. |
| Runtime lookup (4234, 4776), miss and insertion (4785–4855), pending hit (4859 onward). UE looks up runtime state first, consults precache on miss, classifies active work as `TooLate`, creates runtime state and attaches runtime dependencies. | `PipelineStateCache.cpp:210–250` routes both through precache. Split the paths. A runtime miss always publishes a runtime entry. Durin will share an equivalent in-flight native job as a deliberate extension. UE's separate runtime creation does not guarantee that sharing. |
| Threaded consolidation (2075), delayed cleanup (2362), discard and swap (2385), shutdown (5301 onward). Runtime entries can outlive callers and incomplete work survives rotation. | Replace weak wrapper lifetime with device-owned current and previous generations. Promote previous hits, retire unused entries at safe frame boundaries and preserve pending entries. Use synchronized publication first. UE's thread-local maps are an implementation option after correctness. |
| Compilation callbacks (3939, 4040), priority boost (5147), execution (5202). | Move the weak compilation index out of `RHIPipelineCreation.cpp:202–257`. RHI owns pending work until publication. The queue schedules jobs and never serves completed cache hits. Attach prerequisites to recorded runtime work only. |

### Backend identity, eviction and persistence

- UE `VulkanRHI/Private/VulkanRHI.cpp:1906,1977,2032` separates graphics
  state hash, full precache hash and initializer matching. The full hash
  adds target and sample fields. UE compute precache hashes shader and
  specialization constants. Compare fields against Durin validation, including
  ordered layouts, push ranges and shader generations. Preserve full equality
  on collisions. A partial state hash cannot identify executable work.
- UE `VulkanRHI/Private/VulkanPipeline.cpp:2755–2910` derives a graphics
  descriptor key, looks up `GraphicsPSOLockedMap`, creates outside the map
  lock and rechecks on insertion. With LRU enabled a precache can lose its
  native handle immediately. `LRURemove` (3482) deletes the native pipeline,
  while `LRUTouch` (3364) can recreate it. See also
  `VulkanRHI/Private/VulkanCommands.cpp:605` at bind. Durin's
  `VulkanPipelineCache.h:43` erases the whole entry. Split object lookup
  from native residency and protect the exact handle recorded for GPU use.
- UE `VulkanPipeline.cpp:2945–2995` uses a separate compute map keyed by
  shader and specialization data. It does not apply the graphics LRU there.
  Keep compute native lifetime tied to the live compute object, with bounded
  idle retention in Durin. Share compiled layouts across both paths
  (`FindOrAddLayout`, 2409), including Durin's push constant requirements.
- UE `RenderCore/Private/ShaderPipelineCache.cpp:1180–1260` can replay file
  descriptions via RHI. RHI records usage through `FPipelineFileCacheManager`
  (4805). Vulkan cache-open and completion handlers (612, 687) operate on
  driver caches. Durin's `VulkanPipeline.cpp` persists driver bytes.
  A warm driver cache supplies neither a request ID nor a live handle.
  Keep its compatibility checks and persistence unchanged. Bundled PSO
  recording/replay, ray tracing and new backend features are outside this
  graphics/compute lifecycle change.

## Lifetime and acceptance model

| Owner and identity | Retained state | Release or reuse boundary |
| --- | --- | --- |
| Engine material manager, resolved material plus configuration, vertex factory, participation and shader generation | Shared collection, independent observers, unique required completions and any retained request IDs | Cancel one observer independently. Invalidate on replacement, reload or shutdown. Release owned references exactly once, including stale and partially admitted batches. |
| RHI precache, device generation plus kind and validated precache key | Request ID, outcome, use and retention metadata, completion while active | Reuse active work. Keep terminal history through the device generation without pinning resources. Invalidate obsolete generations, reject stale IDs and account for history growth. |
| RHI runtime, device plus kind and complete runtime initializer | Strong typed state, layout, pending dependency or usable backend object | Acquire on runtime demand only. Generation rotation drops cache ownership. Recorded commands keep their state through replay. |
| RHI pending work, exact executable key | Owned inputs, priority, sequence, completion and subscribers | Publish each outcome once before removing the pending entry. Last observer loss cannot abandon queued work. No terminal lookup table in the scheduler. |
| VulkanRHI, device plus backend descriptor | Live object index, reconstruction inputs, shared layouts and separately accounted native handles | Eviction drops residency. Last object release removes its lookup entry. Retire handles and dependencies only after all recorded and submitted uses are safe. |

Use the following cases as a shared test oracle for both kinds. Distinguish
the result of a precache query from the outcome of the current draw.

| First runtime lookup | Expected behavior |
| --- | --- |
| Runtime hit, ready or pending | Return the same runtime identity. Attach any outstanding prerequisite and promote pending work. No new precache admission. |
| Runtime miss, no history | Create runtime work without manufacturing a precache hit or requiring Engine. |
| Runtime miss, active precache | Record late use, publish a distinct runtime state and join the exact pending job when equivalent. A non-equivalent job cannot satisfy the draw. |
| Completed, retained or still resident | Account for first use once, acquire the backend object and avoid redundant native creation. Keep other owners valid. |
| Completed, released or evicted | Preserve successful history. Reacquire or reconstruct before binding. Count recreation separately from first compile. |
| Rejected, failed, canceled or stale | Invalid admission produces no usable ID. Never bind a failed result. Preserve required runtime failure handling and diagnostics. Reject old-generation callbacks and IDs. |

## Implementation Stages

Stages 0–3 are recorded below under [historical evidence](#historical-evidence).
Execute the following stages in order. Each stage must leave a working tree
with passing affected tests. Update the owning contracts in the same change
as each behavioral migration. Follow [build guidance](../Agents/BuildAndRun.md)
and [test selection](../Agents/Testing.md). Search source and tests for every
project in `Durin.dworkspace` (currently Engine and Sandbox) before changing
shared interfaces and validate all affected consumers.

### Stage 4: Specify identities and characterize the current paths

- [x] Trace a material request, optional request, mesh draw and compute dispatch
  from their callers through replay and retirement. Record thread, locks,
  reference owners and invalidation at each handoff. Include direct backend
  callers, test backends and device restart. Identify the frame cleanup hook.
- [x] Produce a field-by-field comparison of collection, precache, runtime and
  backend equality for both kinds against the UE functions above. Include
  vertex input, shaders, fixed state, targets, samples, layouts, specialization
  where supported and diagnostic-only fields. Record unsupported fields and
  justify any weaker equivalence. Default to exact validated equality.
- [x] Add deterministic fixtures with a blocked compiler, forced collisions,
  tiny capacities and observable releases. Characterize existing wrapper
  sharing, dropped handles and eviction. Map each row of the test oracle to
  its target and the stage changing its expectation. Keep baseline tests
  passing and record gaps explicitly before changing production behavior.

### Stage 5: Separate RHI compilation ownership from scheduling

- [x] Move same-key admission and publication to one RHI pending-work owner.
  Recheck on races between lookup, backend acquisition and completion.
  Retain validated inputs before asynchronous use. Avoid waiting, notifying
  or calling a driver under cache or scheduler locks. Document lock ordering.
- [x] Keep one worker, monotonic boosts, FIFO ties and no active preemption.
  Remove the queue's weak completed-work index. Preserve dropped-handle
  reattachment, safe waits, backpressure, metadata accounting and cancellation.
- [x] In `RHIPipelineCreationTests` and `RHICommandListTests` race simultaneous
  submissions, promotion, immediate completion, input destruction, failure
  and shutdown. Require one native attempt per equivalent concurrent miss,
  one terminal notification per subscriber and no retained device cycle.

### Stage 6: Split precache records from runtime pipeline states

- [x] Implement separate graphics and compute precache tables and runtime
  caches. Start with independent internal APIs and migrate public callers
  atomically. Remove the shared weak wrapper path. Expose status, boost,
  first use and release by generation-safe request ID. Make observation
  independent of native ownership. Account for every retained acquisition.
- [x] Implement current/previous runtime lookup, promotion and frame cleanup.
  Publish runtime state on miss and connect it to pending work or backend
  acquisition. Preserve command-list prerequisites for pending hits and
  misses, safe replay, fatal required failure and nonfatal precache failure.
  Never equate a completed history record with a ready runtime object.
- [x] Migrate the material manager to request results in this stage.
  Audit `SceneOcclusion.cpp` (bindable compute state) and
  `SingleLayerWaterRendering.cpp` (readiness probe). Provide nonblocking
  runtime access where rendering can skip work. Preserve fallback behavior.
  Update callers, test helpers and assertions that assumed wrapper equality.
- [x] Exercise all lookup rows, rotations with live commands, reattachment,
  release before and after completion, repeated release, malformed keys,
  stale IDs, shutdown and restart in RHI cache, creation and command tests.
  Verify runtime hits after external references drop and bounded retirement
  of cold states. Update [pipeline cache and binding](../Runtime/Rendering/Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding).

### Stage 7: Centralize Engine submission and material lifetimes

Stage 7 revises Stage 6's release rule after checking UE 5.8
`IsCachedOrCompiling` and `ReleasePrecachedPSO`. Replace per-acquisition
tokens with a reference count per typed request ID. Each Engine batch owns
at most one explicit reference per ID and returns duplicates immediately.
Separate batches release independently. Default material requests remain
transient, matching UE's disabled active-material retention setting.
The accepted material owns shared coverage until invalidation. Observer
loss alone no longer forces recollection. The manager holds the material
only during collection and while required submissions are pending.

- [x] Implement the common Engine batch submission path described above.
  Preserve validation indices through required-first submission, deduplicate
  required completions by request identity and balance retained IDs even for
  duplicates. Make optional work independent of the required completion set.
- [x] Restrict the manager to collection, invalidation, observer lifetimes,
  priority and publication. Check generation around collection, admission
  and completion. Release transient resources on all exits. Keep callbacks
  outside locks and prevent an old completion from reviving retired work.
- [x] Test empty, duplicate, mixed graphics/compute, optional-only, partially
  rejected and failed batches, independent cancellation, priority escalation,
  material replacement, shader reload, proxy withholding and renderer teardown.
  Verify collected pass coverage against actual draws and update
  [material requests](../Runtime/Rendering/Pipeline/LoadPreparation.md#material-requests).

### Stage 8: Separate Vulkan graphics objects from native residency

- [x] Split live graphics object lookup from the resident LRU. Preserve
  constant-time tail selection, creator recheck, rollback and capacity
  accounting. Keep enough owned inputs to recreate without a live material.
  Ensure a precache-only stream cannot displace the rendered working set.
  Release precache-only residency after warm-up unless explicitly retained.
- [x] Touch or reconstruct on runtime use, including a runtime cache hit
  after native eviction. Serialize concurrent reconstruction per key.
  Pin the exact native generation through recording, submission and GPU
  retirement. Cover discarded commands, failed creation, reuse while an
  older generation is in flight, device loss and shutdown. Never destroy
  an in-flight handle based only on frame age.
- [x] Keep compute lookup and idle trimming separate. Verify graphics and
  compute layout reuse, incompatible push ranges, descriptor dependencies,
  concurrent acquisition, accounting and deferred destruction. Preserve
  driver cache load/save and failure recovery.
- [x] In `VulkanRHIIntegrationTests` force a tiny capacity, hold a graphics
  object across eviction and rebind it. Require stable object identity,
  one recreation, valid output and exact retirement counts. Check pinned
  tails, all pinned, rehash, frame trim, failed insertion, concurrent misses
  and compute reuse independently. Restore normal capacity afterwards.

### Stage 9: Accept the complete architecture before performance work

- [x] Run affected cases in `MeshPSOPrecacheVulkanTests`,
  `StaticMeshRenderPreparationVulkanTests` and `VulkanRHIIntegrationTests`.
  Cover reload, renderer fallbacks and all migrated consumers. Reuse
  [applicable passing results](../Agents/Testing.md#choose-execution).
- [x] Demonstrate collection → required completion → last request release →
  first draw → runtime hit → native eviction → redraw → runtime retirement →
  shutdown. Also draw during compilation, dispatch compute and repeat after
  device recreation. Verify actual binding and completion, identical collected
  coverage, optional isolation and repeat material IDs. Include cold and warm
  driver caches. ChainScale alone never executes a draw.
- [x] Reconcile counts for material requests, precache records, runtime
  entries, jobs, backend objects, native creations, recreations, retirement
  and bytes. Check growth across repeated and unique batches and zero live
  device-owned resources after teardown. Remove obsolete indexes and adapters.
- [x] Record tested revisions, targets, results and every remaining UE
  difference with its reason and test. Reconcile runtime documentation,
  including weak-index and native-readiness claims. Block Stage 10 on any
  untested lifetime transition, unexplained deviation or failing consumer.

### Stage 10: Rebaseline, optimize measured costs and close

- [ ] Follow the [reproduction protocol](#reproduction-protocol) and
  [timing isolation](../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
  Reconfirm the original Release ranking on an exclusive quiet lane.
  Compare original Stage 0, pre-alignment `31a609c6c`, accepted Stage 9 and
  final revisions under matched conditions. Report architecture cost and
  subsequent optimization gains separately. Keep driver policy, capacities
  and worker count fixed for each comparison.
- [ ] Reprofile producer identity, registration, queue waits, dispatch and
  residence. If worker residual remains material, split dependency and layout
  acquisition, object setup, creator lock, insertion and resource release.
  Distinguish preparation savings from work shifted to first draw or rebind.
  Measure those separately with the Stage 9 workload.
- [ ] Select only costs exceeding observed spread. Reconsider hash reuse,
  scheduling or driver parallelism only with new evidence and a recorded
  decision. Change one variable per comparison. Recheck affected lifecycle
  tests and investigate regressions in memory, first use and recreation.
- [ ] Apply the original large-batch improvement gate against Stage 0 and
  report all sizes against the other controls. Explain changes in admission,
  repeat hits, native counts and small batches. Record revisions, distributions,
  raw artifact locations and unresolved risks. Remove probes, restore default
  settings, rebuild affected tests and verify final coverage before closure.

## Stage 9 architecture acceptance

Compared the Stage 9 tree based on `7b8bbafc5` with UE 5.8.2 CL 56702186.
The commit carrying this section and the Stage 9 trailer identifies the
tested source. Paths below are relative to each module's Private directory.
The [Stage 4 inventory](#stage-4-baseline-audit) describes the old tree.
The following checks supersede its conclusions about live wrappers.

| Layer and UE source | Durin key, owner and release | Evidence and deliberate differences |
| --- | --- | --- |
| Engine, `PSOPrecache.cpp:230–278`, `PSOPrecacheMaterial.cpp:197–278,450–457,561–565,915` | The accepted material owns work for the resolved resource and shader generation, feature level, preparation configuration, factory and declaration, topology, flags and participation. Priority can change. The manager indexes weakly. Batch destruction balances one retained ID per unique admission. | MaterialReplacementReleasesRetainedPassBeforeNotification checks 32 repeat observers, one collection, one retention and zero before notification. MaterialRequestIndexPreservesLiveKeysAcrossSweepsAndObserverChurn covers distinct keys. Durin's independent observers support component replacement. ComponentPSOSetsWaitOnlyForRequiredWorkAndIgnoreLateBatches and OptionalCompilationDoesNotBlockNewUrgentRequiredCollection isolate required waits. |
| RHI history, `PipelineStateCache.cpp:2559,2796,2870,2927,2997`, Vulkan `VulkanRHI.cpp:1906,1977,2032` | Device and kind scope validated keys. Shader code identity and entry points, normalized fixed state, vertex input, compatible targets, samples and ordered layout describe graphics. Compute uses its shader and layout. Full equality resolves collisions. Device, kind and index address a record. Outcomes survive release. | Durin validates its own shader stages and push ranges and uses full keys to protect executable identity. Explicit retention and first-use policy replace vendor heuristics. RequiredRetentionUpgradeFollowsTheCurrentAttempt covers reacquisition. The restart test rejects the old ID before accepting new work. |
| RHI pending jobs and runtime, `PipelineStateCache.cpp:2362,2385,3939,4040,4234,4776–4859,5301` | The pending table owns one job per executable key through publication. The queue borrows it. Runtime graphics compares shader, declaration and fixed-state handles, topology, layout and compatible attachments. Compute uses its canonical key. Current and previous maps own typed states. | Synchronized maps rotate on submitted frames to match Durin's frame boundary. FrameRotationRetiresColdEntriesAndPreservesSharedPendingWork covers promotion and pending survival. DrawJoinsPendingWarmupAndBindsAfterPublication records a real draw while creation is blocked. Durin can join identical work across caches. One pending job, one join and TooLate yield two graphics creations because a transient warm-up discards its handle before bind. CloseSettlesQueuedWorkAndJoinsActiveCompilationBeforeRetirement covers shutdown. |
| Vulkan, `VulkanPipeline.cpp:2723–2904,3269,3319,3364,3416,3442,3482` | The graphics descriptor indexes live objects. Only positive references can be acquired. The LRU owns resident generations. Commands pin the exact bound generation. Compute retains complete objects. Structural layouts share validated descriptions. Driver bytes require a compatible device and UUID. | Durin serializes creation and bounds residency by count because it has no reliable per-pipeline driver size. Sealed submissions require actual use protection. ConcurrentSameKeyMissReservesOnlyOneSlot, DeferredDeletionCannotUnlinkReplacementWithSameKey, DiscardReleasesEvictedRecordingWithoutSubmission and the readback test cover those choices. |

### Lifecycle and accounting

The mesh tests compare collected and drawn identities, including the
shadow pass. The retained Engine batch goes out of scope before five mesh
draws. Its ID moves from one reference to zero and records Ready first use.
The Vulkan test uses a controlled shader and a one-entry graphics LRU so
it can force eviction without adding a renderer policy or an Engine
dependency to VulkanRHI.

`RuntimeHitRebuildsWhileOldRecordingPinsItsExactGeneration` runs this
sequence twice, starting with an absent driver file and then loading the
first device's saved payload. It restores the previous file afterward.

| Checkpoint per device | Observed invariant |
| --- | --- |
| Required completion and final release | One graphics and one compute history record, two native jobs, no runtime entries. A second graphics release fails. Frame cleanup precedes acquisition. |
| Dispatch, draw, eviction and redraw | Two runtime entries, three total native jobs, zero pending descriptions. Compute reuses one native pipeline. Four graphics creations comprise warm-up, runtime acquisition, displacement and one reconstruction. Two evictions leave one resident entry. Readback checks the second scissor and old generation expiration. |
| 32 repeated pairs | Stable request IDs, wrappers and both metadata totals. |
| Two frame rotations | Both maps empty. Each wrapper still has one immediate recording owner. Clearing the active bindings expires both wrappers and lowers the RHI byte count. Both history records survive. |
| Eight additional compute layouts | Nine compute records and resident objects, nine compute creations, eleven total jobs, zero unfinished description bytes. Both metadata totals grow. |
| Device exit | Copies of the two accounting counters observe zero bytes after teardown. They retain no pipeline objects. Cold and warm loads are zero and one respectively. |

Byte checks cover the logical leases for jobs, history and wrappers and
the separate Vulkan leases for objects, generations, layouts and render
passes. Material coverage is checked by collection, observer and retention
counts. Interned CPU descriptions may outlive a device. These checks do
not measure allocator overhead, process memory or driver-private bytes.
No timing or throughput work was run.

### Win64 Debug memory reconciliation

The following inline sizes come from MSVC type records for this build.
Match current fields when inspecting incremental PDBs, particularly
`Batch`, `RetainCount`, `RenderTargets` and generation `Metadata`.
Inline sizes exclude separately allocated storage. Logical reservations
below already include their own allowances. Do not add the two columns.

| Owner | Inline bytes | Lifetime and logical charge |
| --- | ---: | --- |
| Material work / observer / batch | 416 / 136 / 104 | Each live observer owns its own state. Weak slots are pruned on growth. The manager sweeps expired entries after at least 256 insertions. Completed retained batches drop the required vector and keep only release obligations. Invalidation drops the batch. |
| History record / graphics key / compute key | 112 / 320 / 144 | Add entry point capacities plus terminators. With short names the pair costs 464 + 272 = 736 bytes. Eight more compute keys add 2,176 bytes after job retirement. |
| Pending job | 72 | Unfinished bytes include the job, key variant and owned description. The pending table removes these from its counters at publication. Job destruction follows notification. |
| Runtime graphics / compute wrapper | 48 / 32 | For the empty-layout fixture the two wrappers with map entries and allowances reserve 600 + 464 bytes. Their compilation states reserve 608 + 416. Combined with history this explains 2,824 bytes still observed after map retirement until both bindings are cleared. |
| Vulkan graphics object / generation / compute object | 784 / 48 / 224 | Native accounting reserves key bytes plus object and input allowances, separate graphics generations and dependency leases. Eviction detaches one generation. The last recording or GPU owner releases the old handle. Driver payload size is a separate persistence metric. |

### Stage 9 validation

Win64 Debug DurinEditor, MSVC x64. The combined run passed 726 cases
across 13 targets. Local log
`Build/.agent-state/logs/20261226-043418-119057-3096-ctest.log`.
The `all` build and separate builds of VulkanCreationQualificationTests
and MeshPSOPrecacheVulkanQualificationTests passed. The redundant
Vulkan test submission adapter and unused includes were removed.

| Target | Passed |
| --- | ---: |
| RHIPipelineCreationTests | 29 |
| RHICommandListTests | 254 |
| VulkanRHIIntegrationTests | 176 |
| RendererSceneContractTests | 188 |
| MeshPSOPrecacheVulkanTests | 9 |
| StaticMeshRenderPreparationVulkanTests | 13 |
| RendererResourceReloadVulkanTests | 2 |
| MaterialRenderingVulkanTests | 16 |
| EditorGridVulkanTests | 8 |
| PostProcessVulkanTests | 1 |
| WaterSurfaceRenderingVulkanTests | 4 |
| VolumetricCloudVulkanTests | 1 |
| ThumbnailVulkanTests | 25 |

## Stage 8 Vulkan graphics residency

Checked UE 5.8.2 CL 56702186 `VulkanPipeline.cpp` at object removal
(2723), lookup and precache (2771–2804), publication (2882–2904), frame
trim (3269), touch and recreation (3364), native deletion (3416), bind
(3442) and LRU removal (3482). `VulkanCommands.cpp:605` touches the
PSO before using the pending state. The UE command buffer has one
`BindPipeline` for both kinds. Durin keeps that interface and uses
`LRUTouch` at graphics bind, including command-buffer state restoration.

- The former LRU removed object identity with the native cache entry.
  A separate graphics index now pins only positive RHI reference counts.
  Deferred destruction removes the matching pointer under the index lock.
  A replacement cannot be erased by its predecessor. Live PSOs retain the
  shader modules, declaration, initializer and structural layout for reuse.
  The creator rechecks under serialization and can restore a failed reservation.
- Graphics job purpose travels with creation inputs, outside the key.
  Transient warm-up handles are destroyed before cache publication.
  Retained warm-ups stay outside the rendered LRU until runtime promotion.
  Occupancy counts rendered entries. Compiles count warm-ups and recreation.
  Compute retains its independent object cache. Structural layouts and driver
  cache load, compatibility and persistence continue through the same manager.
- Durin keeps its cache-only frame trim and serialized creator. UE's
  frame-age shortcut for immediate deletion is unsafe for Durin's sealed
  submissions. The existing primary payload and secondary allocation owners
  pin each bound handle and its layout. Release follows discard, GPU completion
  or device-stop teardown after a queue failure. No extra command buffer API
  or CPU wait was introduced. See [the ownership contract](../Runtime/Rendering/Pipeline/RendererResourceRecovery.md).
- Searched Engine and Sandbox. Both ordinary binding and automatic restoration
  now retain the returned generation. Direct RHI callers still use the same
  typed states. No Sandbox consumer needed changes.

The capacity-one test precaches, draws, evicts during recording and rebinds
the same runtime state. It checks a single remaining owner of the old
generation, expiration after readback, pixels outside the first scissor,
stable object identity, four native creations (warm-up, runtime, displacement,
rebuild), two evictions and one resident slot. Further tests cover discard,
deferred removal racing replacement, eight concurrent rebuild callers,
shader rejection rollback, explicit promotion, warm-up isolation and frame
trim after rehash. Tests use fresh devices and scoped capacity changes.
Device loss is simulated by the isolated Vulkan queue failure tests.
No physical device loss was induced.

Win64 Debug DurinEditor, Windows MSVC x64, `61d824a15` plus Stage 8 changes.
The final combined run passed all 725 cases across 13 targets.
Local log: `Build/.agent-state/logs/20261226-042036-903964-58512-ctest.log`.

| Target | Passed |
| --- | ---: |
| RHIPipelineCreationTests | 29 |
| RHICommandListTests | 254 |
| VulkanRHIIntegrationTests | 175 |
| RendererSceneContractTests | 188 |
| MeshPSOPrecacheVulkanTests | 9 |
| StaticMeshRenderPreparationVulkanTests | 13 |
| RendererResourceReloadVulkanTests | 2 |
| MaterialRenderingVulkanTests | 16 |
| EditorGridVulkanTests | 8 |
| PostProcessVulkanTests | 1 |
| WaterSurfaceRenderingVulkanTests | 4 |
| VolumetricCloudVulkanTests | 1 |
| ThumbnailVulkanTests | 25 |

The `all` build and VulkanCreationQualificationTests and
MeshPSOPrecacheVulkanQualificationTests builds passed. Timing qualification
and Metal execution were not performed.

## Stage 7 Engine submission and ownership

Compared UE 5.8.2 CL 56702186 `Engine/Private/PSOPrecache.cpp:230–278`
with `PSOPrecacheMaterial.cpp:197–278,370–457,798–820,899–918`. The shared
Engine entry submits graphics and compute, keeps validation tied to source
indices and returns unique required observations. Durin retains required-first
submission, explicit admission failures, game-thread collection, independent
observers and a render-thread pump. No collector or observer callback runs
under the manager lock. Admission still serializes with device invalidation.

Two earlier contracts changed.

- The weak material list and observer churn test forced recollection after
  the last observer disappeared. Accepted materials now own coverage across
  observer changes. Only pending manager entries hold a strong resource
  reference after collection. Replacement detaches all requests before
  notifying observers. Retirement drops both pending and completed retention.
- UE `RHI/Private/PipelineStateCache.cpp:2796–2828,3067–3116` counts
  independent cached admissions by ID. Durin's per-acquisition token map
  protected a test-only release pattern. A counter now tracks independent
  owners. The move-only batch immediately returns duplicate references.
  Callers cannot infer ownership from a copy of a required observation.
  Ordinary material passes still use transient requests. Explicit retention
  is available per description without introducing a global setting.

Engine and Sandbox were searched. Single-layer water and Engine test
submission sites now use the common path. RHI and backend tests can still
exercise direct device admission. See [material requests](../Runtime/Rendering/Pipeline/LoadPreparation.md#material-requests)
and [RHI ownership](../Runtime/Rendering/Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding).

Behavior checks cover empty and optional-only collections, mixed cloud
graphics and compute routes, stable validation provenance across required-first
submission, partial rejection, failed duplicates, independent cancellation,
priority, observer loss, completed coverage reuse and close with work pending.
Upgrading a required transient history hit to retained can create a new
attempt for the same ID. The batch follows that attempt. Optional admissions
never replace a required wait. Vulkan tests compare collected descriptions
against final draws, check proxy withholding, shader reload and retirement
before material replacement callbacks. The replacement test uses the real
Vulkan fixture because the compute-only fake cannot perform rendering setup.

Win64 Debug DurinEditor, Windows MSVC x64, `16ae3c734` plus Stage 7 changes.
All 983 cases in 11 targets passed in the final combined run.
Local log: `Build/.agent-state/logs/20261226-040126-477842-59232-ctest.log`.

| Target | Passed |
| --- | ---: |
| RHIPipelineCreationTests | 29 |
| RHICommandListTests | 254 |
| VulkanRHIIntegrationTests | 170 |
| RendererSceneContractTests | 188 |
| MeshPSOPrecacheVulkanTests | 9 |
| StaticMeshRenderPreparationVulkanTests | 13 |
| RendererResourceReloadVulkanTests | 2 |
| WaterSurfaceRenderingVulkanTests | 4 |
| VolumetricCloudVulkanTests | 1 |
| ThumbnailVulkanTests | 25 |
| WorldTests | 288 |

The `all` build verified the exported material destructor across modules.
VulkanCreationQualificationTests and MeshPSOPrecacheVulkanQualificationTests
built successfully. Timing qualification, cooked Game and Metal were not run.

## Stage 6 cache separation

Checked UE 5.8.2 CL 56702186 in `RHI/Private/PipelineStateCache.cpp`.
Runtime graphics and compute probe their own maps (4776, 4234), consult
history on misses and classify active warmup as late. See also
`DiscardAndSwap` (2385), `ReleasePrecachedPSO` (2796), query and mark used
(2870), delayed cleanup (2997), first-use cleanup (3050), retention reentry
(3067) and frame processing (4086). Durin's
[pipeline cache contract](../Runtime/Rendering/Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding)
defines the implemented behavior.

- Runtime lookup uses synchronized current/previous maps per kind. Durin
  rotates at each submitted RHI frame and promotes previous hits. It does
  not copy UE thread-local consolidation or configurable discard intervals.
  The pending owner still coalesces equivalent executable work.
- History compares full canonical keys and survives native eviction. Each
  ID validates device generation, kind and index. Stage 6 assigned a token
  per acquisition. Stage 7 replaced those tokens with release by ID. Automatic first
  use and explicit retention are independent options. Durin defaults to
  transient observation and has no UE vendor-specific residency policy.
  Account for history growth per unique key in Stage 9.
- The former shared-wrapper contract blocked separation. Material work now
  holds transient results and boosts by ID. Scene occlusion polls runtime
  states for dispatch. Water checks the precache outcome and keeps its
  existing fallback. Static mesh tests compare collected and drawn request
  IDs before ordinary acquisition. Vulkan tests obtain native references
  through runtime or direct creation. Engine and Sandbox source and tests
  were searched. No Sandbox caller needed migration.
- Four material fixture assertions depended on precreating runtime wrappers
  to seed history. The fixtures now submit actual precache requests.
  `AsyncPoolReuseWaitsForTheRecordedTerminalJoin` also reproduced Pending
  in isolation after CPU flush on threaded Vulkan. The test now waits for
  submission publication before applying the original GPU timeout and
  reuse assertions, following [the exact wait contract](../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion).
  Production GPU wait behavior is unchanged.

Coverage includes malformed descriptions, blocked shared work, failure
followed by runtime acquisition, dropped callers, independent subscriptions,
promotion, first use, early and repeated release, renewed retention, stale
generation and wrong kind, observed native destruction, recorded commands
surviving rotation and shutdown, actual Vulkan frame promotion and cold
retirement, and runtime reacquisition after native eviction. Stable Vulkan
object identity across native eviction remains Stage 8 work.

Win64 Debug DurinEditor, Windows MSVC x64, `dc3ed949b` plus Stage 6 changes.
The final combined run passed 689 cases across ten targets.

| Target | Passed |
| --- | ---: |
| RHIPipelineCreationTests | 29 |
| RHICommandListTests | 254 |
| VulkanRHIIntegrationTests | 170 |
| RendererSceneContractTests | 183 |
| MeshPSOPrecacheVulkanTests | 8 |
| StaticMeshRenderPreparationVulkanTests | 13 |
| RendererResourceReloadVulkanTests | 2 |
| WaterSurfaceRenderingVulkanTests | 4 |
| VolumetricCloudVulkanTests | 1 |
| ThumbnailVulkanTests | 25 |

Local log: `Build/.agent-state/logs/20261226-034204-027347-16800-ctest.log`.
VulkanCreationQualificationTests and MeshPSOPrecacheVulkanQualificationTests
built successfully. No timing qualification or Metal execution was performed.

## Stage 5 compilation ownership

Checked UE 5.8.2 CL 56702186 `RHI/Private/PipelineStateCache.cpp`.
`TryAddNewState` (2559–2740) rechecks under write ownership and publishes
the task before invoking creation outside the lock. `PrecacheFinished`
(2927–2960) handles completion racing the return from admission.
`SetPrecachePriorityInternal` (3278–3314) accounts for boosts before the
task starts. Graphics and compute report completion to their respective
caches (3939, 4040). Durin registers exact pending work once under exclusive
access and supplies a lazy publication event synchronized with completion.
It keeps one worker and shares equivalent jobs across both acquisition
routes. UE's precache history and separate runtime maps remain Stage 6 work.

See [internal pipeline compilation](../Runtime/Rendering/Pipeline/RendererResourceRecovery.md#internal-pipeline-compilation)
for ownership, lock order and shutdown. A fresh wrapper after publication
now probes the backend even when another equivalent wrapper survives.
During a stalled lookup the registered job contributes to unfinished count.
Description bytes accrue only for owned queued or executing inputs.

New regression coverage:

- `EquivalentDrawSubscribesDuringLookupAndRechecksBackendAfterPublication`
  joins a pending graphics lookup through another declaration, promotes the
  draw and verifies a new backend probe after immediate resident publication.
- `OutOfOrderMissesPreserveAdmissionOrderAndPublishFailureOncePerSubscriber`
  reverses lookup completion, promotes the earlier job, observes two inline
  subscribers reentering after failure and counts one attempt per miss.
- `CloseJoinsLookupAndDiscardsLateHitOrMissWithoutRetainingDevice` blocks
  each lookup outcome across shutdown and checks cancellation, event
  completion, zero native attempts and backend capture release.
- Existing blocked-creator, input destruction, metadata, pending reattachment,
  concurrent close, queued cancellation and replay cases remain passing.

Win64 Debug DurinEditor, Windows MSVC x64, `4f4b0c364` plus Stage 5 changes.
Final combined run passed RHIPipelineCreationTests 24/24, RHICommandListTests
254/254, VulkanRHIIntegrationTests 169/169, MeshPSOPrecacheVulkanTests 8/8
and StaticMeshRenderPreparationVulkanTests 13/13. Local log:
`Build/.agent-state/logs/20261226-031950-412975-52704-ctest.log`.
No public acquisition signature changed. Metal execution and throughput
qualification were outside this Windows correctness run.

## Stage 4 baseline audit

Observed on Durin `8a7860bab` against the UE revision above. These are
current behaviors. The lifetime model describes the target. Source paths
below use the same Runtime roots as the comparison.

### Identity by layer

| Boundary | UE 5.8.2 | Durin before migration |
| --- | --- | --- |
| Material | `Engine/Public/PSOPrecache.h:29–72,171,282–305` compares material pointer, feature level, factory type, custom declaration and packed options. | `Engine/Private/PSOPrecacheMaterial.cpp:303–348` checks live material, feature level, shader reload generation, factory type and frozen default elements, all options and preparation config (feature level, forward, hybrid, hit proxy, wireframe support, version). Hash uses a subset. Priority boosts shared work. Each observer can cancel independently. |
| Options and coverage | Primitive type, main/depth/custom depth, shadow/two-sided, culling, mobility, lighting, material, spline/skinning, LOD, WPO, distance, stencil, base format and RT geometry flags select permutations. | Topology, main pass, shadow, wireframe and orientation are explicit. Material and factory supply other supported variants. UE-only flags have no independent bits. Collector index, required flag and priority control attribution and submission, never executable identity. |
| Minimal draw | `Renderer/Public/MeshPassProcessor.h:478` compares declaration, shader resources and indices, fixed-state handles, topology, depth bounds and shading rate policy. | `GraphicsMinimalPipelineState.cpp:23` and its header compare VS/FS handles, declaration elements, layout values, topology, alpha-to-coverage and raster/depth/blend values. Local IDs belong to a pass. Persistent slots are pinned by live sources. State buckets further compare factory/layout keys, draw parameters, index buffer/offset, bias, streams and vertex/fragment bindings. Neither ID is a PSO cache key. |
| Graphics wrapper | `RHI/Public/RHIResources.h:4748` uses shader, declaration and fixed-state handles plus the pass fields below. Dedicated precache uses the hash path above. | Both public routes share `FGraphicsEqual`. Compare VS/FS, declaration and raster/depth/blend handles, topology, multisample, original layout value and exact or valid equivalent targets. Bucket uses handles, topology and first color format. Different wrappers may share a compilation. |
| Vertex input | UE Vulkan conditionally hashes the declaration. Match compares state contents. Backend serializes input key, bindings and attributes. | Declaration cache zeroes the suffix from the first None. Executable key preserves ordered stream, offset, type, attribute, stride and input rate up to that sentinel. The cache owns declarations to shutdown. |
| Shader | Vulkan state hash uses stage code hashes. Runtime can also distinguish geometry, mesh, amplification and work graph resources. | VS/FS or CS only. Validated keys include platform, backend, intermediate/output formats, settings digest, code format, per-stage hash, shader identity and entry point. Reload generation belongs to material admission. Debug names and worker priority are excluded. |
| Raster and samples | UE hashes fixed-state descriptions plus primitive type, depth bounds, shading rate and variable-rate policy. Vulkan serializes topology, rasterizer, samples, shading rate, combiner and alpha-to-coverage. | Preserve topology, polygon/cull/front face, depth clamp and bias enables, line width for lines, raster samples and alpha-to-coverage. Normalize other widths to one and signed zero to zero. Dynamic bias constant, clamp and slope come from the draw. No independent depth-bounds or shading-rate key. |
| Depth and stencil | Vulkan full precache hash explicitly omits depth format/flags (`VulkanRHI.cpp:1980–2030`). Matching still checks them. Runtime also compares depth/stencil load, store and access. | Keep depth format and read-only depth. Keep test/write, compare (Less if test disabled), stencil enable, front/back compare, fail/pass/depth-fail, masks and reference. Reset disabled stencil fields. Load/store operations are pass state. Never infer executable equivalence from UE's hash omission. |
| Color and pass | UE runtime compares enabled targets, formats and masked flags (sRGB/shared, also depth-targetable for depth), samples, subpass hint/index, multiview, density attachment and conservative raster. | Compare active count, formats, per-slot resolve presence and active blends. Keep enable, source/destination color and alpha factors, both operations and write mask. Disabled blends preserve only write mask. Validate sample compatibility before reducing target identity. No separate UE subpass, multiview, density or conservative-raster fields. |
| Compute | `RHIResources.h:4935` compares CS handle and specialization constants. Precache uses shader hash plus constants. Vulkan seeds the constants hash with the shader key. | Wrapper, compilation and backend all use the validated CS key including XYZ thread-group size and layout. No specialization constant input in either Durin initializer. Never drop layout or group size to mimic UE. |
| Layout and backend | `VulkanPipeline.cpp:1228–1266,1284` serializes the graphics fields above plus descriptor bindings, shader keys/hashes, specialization and render-target description. Layout lookup uses descriptor-set layout info, checks graphics kind on hits and supplies bindless mode at construction (2409). | Both Vulkan maps consume the RHI executable keys unchanged. Set position matters. Sort bindings within each set by slot, retain stage, slot, type and array size. Sort push ranges by offset, size and stages. Layout map shares the canonical layout across kinds. |
| Interning and diagnostics | UE precache tracking and executable runtime maps have different lookup contracts. | `RHIResources.cpp:639–735,776–910,962–985` interns layout, elements and blends in mutex-protected weak pools with content checks within hash ranges. Default key equality relies on those shared identities. Only compare validated keys. Engine validation tracks the tagged canonical key and outcome under its own lock until reset. It cannot supply a pipeline. |
| Persistent data | UE file replay and Vulkan driver cache are separate paths. | `VulkanPipeline.cpp:594–652` checks magic, schema, size, vendor, device, UUID and inner Vulkan header. Compatible data seeds the driver only. Rejected data falls back to an empty cache. |

### Ownership trace

1. Game thread: material admission registers weak work under the manager
   mutex, unlocks for collection and rechecks currency after relocking.
   The accepted resource and collected inputs survive submission. Required
   requests enter first and keep wrappers until polled. Optional wrappers
   drop after admission. Pending work holds inputs independently. The render
   thread pump checks observers under their lock, retires abandoned or stale
   work and notifies outside the manager lock. Replacement, reload, config
   changes and shutdown invalidate coverage. UE uses lifecycle IDs and
   completion events at this boundary.
2. Recording thread: `MeshPassProcessor.cpp:171–191` resolves the scoped ID,
   applies cached targets and binds on change. `SceneOcclusion.cpp:292–326`
   keeps two compute precache wrappers in feedback and skips dispatch until
   ready. Water probes readiness. Ordinary graphics and compute acquisition
   enter the same cache as precache. `RHICommandList.cpp:3106–3145` promotes
   pending jobs, attaches publication prerequisites and records validation
   and typed state for replay. Replay requires success. A ready state needs
   no pending gate.
3. Admission lock order today: cache mutex → queue mutex → Vulkan statistics
   lock on lookup. Graphics lookup precedes cold validation, compute follows
   validation. Weak wrapper entries retain metadata and graphics pointer
   owners until replacement, admission pruning or close. Sweeps run after
   60 seconds or a surviving-entry budget with floor 256. The queue compares
   complete tagged keys in each hash range. Its weak index can find terminal
   results while owned. A queued or active entry owns inputs and compilation
   even after every wrapper drops.
4. Single worker: select highest priority with FIFO ties under queue lock.
   Release it before creation. Vulkan releases statistics access before
   taking the creator mutex, rechecks, reserves a victim and releases table
   access for driver calls. Failure cancels the reservation. Success publishes
   a strong backend entry and shared compiled layout. Layout eviction drops
   the oldest map reference. Queue accounting decreases before publication.
   The compilation mutex protects native publication. Signal after unlocking.
   A zero unfinished count alone cannot prove a particular result is ready.
5. Direct paths: Mona surface and MonaImGui keep format-indexed native refs
   and call synchronous creation. Validation forwards to the inner device.
   Vulkan validates and enters the same manager, bypassing RHI wrappers and
   queue. Metal's macOS adapter returns no lookup hits and calls Metal
   creators on the worker. Test RHIs inject find/create callbacks. The
   blocked fake counts creations without a driver. Sandbox has no separate
   direct creation caller in the searched source. Metal was source-reviewed
   only on this Windows host.
6. RHI execution: `VulkanContext.cpp:398` trims both maps at begin frame,
   retaining pinned objects and up to 64 unused per kind. Capacity pressure
   instead removes the tail even when pinned. Bind uses the object's native
   handle. Last release queues deletion. `VulkanDevice.cpp:172–235` swaps
   incoming batches under a mutex and releases after end-of-pipe completion,
   quarantining failures. This differs from UE graphics handle reconstruction
   on touch. No reconstruction happens inside a live Durin object today.
7. Game thread after render-thread join: `RHIGlobals.cpp:178–205` broadcasts
   release, flushes replay and closes the native cache. Close clears maps,
   cancels queued entries outside the queue lock and joins the drain under
   close serialization. A late publication sees closure. Stop the RHI thread,
   reset the cache, flush deferred resources and shut down the device.
   Reinitialization constructs a new cache. Observations retain outcome only.

### Oracle coverage and remaining changes

Case names below are suffixes or distinctive substrings. Stage 4 tests
describe existing behavior. Replace their transitional assertions in the
stage indicated. Keep release, safety and coverage checks.

| Lookup row | Passing baseline evidence | Change still required |
| --- | --- | --- |
| Runtime hit | RHICommandListTests: `RecordedPipelineRequestsRetainPrecacheIdentityAndResolveBeforeReplay`, `RecordedReadyPipelineReplaysAfterCacheShutdown` | Stage 6 keeps runtime identity across external drops and tests rotation independently of precache. |
| Miss without history | RHICommandListTests: cold dispatch in the recorded-request case, `GraphicsBucketCollision` forces identical wrapper hashes with different layouts and equivalent declarations with shared compilation. | Stages 5–6 keep exact job equality, verify runtime misses never create history and test collisions again on the new indexes. The forced collision today is at the graphics wrapper boundary only. |
| Active precache | RHIPipelineCreationTests: `DroppedHandlesKeepSharedCompletion`, `PriorityBoostReordersQueuedSharedWork`. RHICommandListTests: recorded child draw with blocked compiler. | Stages 5–6 retain one equivalent job, separate runtime identity and report late use. |
| Completed and resident | RHIPipelineCreationTests: `ResidentComputeHit` proves wrapper expiration, synchronous backend reuse, within-set slot normalization and a miss after swapping sets. | Stage 6 adds first-use accounting and balanced retention. Stage 7 deduplicates material waits. |
| Released or evicted | VulkanRHIIntegrationTests: `GraphicsEvictionLeavesLivePrecacheWrapperOutsideTheBackendMap` shows three creations, two evictions and one slot. The live wrapper returns the old object while direct creation returns a new one. RHIPipelineCreationTests: `OutcomeMetadataSurvives` observes destruction. | Stage 8 requires stable live graphics identity with native recreation. Test actual redraw, in-flight generations and compute retention separately in Stages 8–9. |
| Invalid, failed, canceled or stale | RHICommandListTests: `MalformedPrecacheDescriptions`, `ExitCompletesSubmittedDraw`. RHIPipelineCreationTests: `FailedComputeResult` shows live failure reuse, retry after release and a fresh cache owner, `CloseSettlesQueuedWork` covers cancellation. MeshPSOPrecacheVulkanTests: `ShaderReloadRetiresStaleCoverage`. | Stages 6–7 add stale request ID rejection and explicit release races. The fresh owner is a fake backend. Stage 9 must exercise device restart with the new API. |

MeshPSOPrecacheVulkanTests also covers empty/optional-only batches and
collected draw coverage. StaticMeshRenderPreparationVulkanTests covers
replacement and publication. These baseline passes do not qualify future
runtime changes or measure throughput.

Win64 Debug DurinEditor, Windows MSVC x64, runtime at `8a7860bab` plus
the Stage 4 tests. RHICommandListTests 253/253, VulkanRHIIntegrationTests
169/169, MeshPSOPrecacheVulkanTests 8/8 and StaticMeshRenderPreparationVulkanTests
13/13 passed in the combined run. Only RHIPipelineCreationTests changed
after that run. Its final rerun passed 22/22 with the same preset and
environment. No production, generated input or toolchain changes.
Local CTest logs in `Build/.agent-state/logs/` use prefixes
`20261226-030733-379034-42240` and `20261226-031028-313001-31872`.

## Reproduction protocol

Record revision, CPU, GPU, driver, preset, validation and tracing settings,
cache capacities, driver cache state and CPU log for every comparison.
Keep raw data under `Build/` or in a retrievable CI artifact. Treat shared
GPU runs as diagnostic even when the CPU window passes.

Run the single-case `MeshPSOPrecacheVulkanQualificationTests` target by exact
name with a report. Preserve `Testing/Temporary/LastTest.log` from the preset
build tree before the next run because CTest can truncate passing XML output.
Keep its ChainScale workload and timing boundaries on both
revisions. Compare like instrumentation and retain the probe patch with raw data.
Use optimized runs for prioritization. For each size and metric compare the
median shift with the larger within-run range. Require improvements beyond
that spread in required-ready and total time at 1024 and 4096 for final acceptance.
Repeat inconclusive comparisons in a quiet lane. Investigate regressions beyond
spread in admission, repeat hits or smaller batches and explain any change in
native counts. Treat five-sample P95 as a maximum, not a tail estimate.

1. Prepare the accepted default material, local static mesh factory and renderer
   configuration outside the timer. Use a fresh material request manager for
   each batch and one device across the run. Start a layout counter at 1.
2. Run sizes 64, 256, 1024 and 4096, descending for warm-up and alternating
   ascending and descending for five measured rounds. Before each round require
   ten one-second CPU samples with mean ≤15% and maximum ≤25%. Log batch CPU too.
   On Windows the test checks a rolling window for up to 90 seconds per round.
   Set `DURIN_PSO_CHAIN_DIAGNOSTIC=1` only for diagnosis under contention to
   log the first window and proceed regardless of CPU load. Other hosts need
   external CPU sampling. No test mode can establish GPU exclusivity.
3. Increment the counter before each group of four inputs. Add four times
   `counter % 128` to the position stride and four times `counter / 128`
   (integer division) to both tangent stream strides. Toggle wireframe with
   bit 0 and shadow casting with bit 1. Keep all handles through a second pass.
4. Time manager admission through real `CollectPSOPrecacheData`, required
   readiness via `Pump`, then zero `UnfinishedRequests` including optional work.
   Poll at 1 ms. All three are cumulative from first admission. Measure repeat
   hits separately and verify matching IDs. The scope excludes asset loading,
   source shader compilation, draw submission and GPU execution.
5. Separate queue residence P50/P95, lock waits and selection plus dequeue.
   Count scanned entries, peak queue, backlog at admission end, native calls
   and evictions. Time both front-end and worker map lookups, victim selection
   plus removal, and both `createPipelineLayout` and `createGraphicsPipelines`.
   Count unique `FPipelineLayoutDesc` values per batch. Track worker
   creation residual separately. Producer and worker overlap. Never add their
   totals or sum individual queue waits to estimate wall time.
6. Report per-size median and nearest-rank P95 (maximum of five), plus raw
   counts and ranges. On the original configuration each request averaged
   11 descriptions. Investigate differences in supported passes or wireframe
   before comparing machines. A 512-slot run is optional sensitivity analysis.

## Historical evidence

These results describe the earlier architecture. Recommendations in this
section are historical. The implementation stages above govern future work.

| Original stage | Commit | Outcome |
| --- | --- | --- |
| 0 | `acd2e2699` | Retained ChainScale and measured the baseline. |
| 1 | `767f783a2` | Shared Vulkan graphics and compute layouts. Exclusive timing remains open. |
| 2 | `632a63e3b` | Adopted direct LRU tail selection for the previous cache. |
| 3 | `31a609c6c` | Tested queued reattachment and profiled submission. Deferred the heap. |

### Stage 3 submission profile

Compared the Stage 2 result with a fresh run of the same runtime at
`632a63e3b` on the Stage 0 host. Win64 Release DurinEditor used 2048 graphics
slots, the loaded driver cache, validation and Tracy off. Each series uses
one warm-up followed by five alternating rounds. The control and both
breakdowns passed all 15 CPU windows. Treat timings as diagnostic on the shared
GPU. No priority, worker count or scheduling policy changed.

At 4096 requests, the following medians in ms compare like queue probes.
Residence is the median of each batch's per-entry percentile. Lock columns
are cumulative waits on the queue mutex from three distinct sites.

| Run | Dispatch | Producer | Drain | Completion | Residence P50 / P95 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Stage 0 | 439.92 | 84.28 | 2.79 | 8.06 | 794.27 / 1469.65 |
| Stage 1 rerun | 26.77 | 15.43 | 7.11 | 27.14 | 1.214 / 117.08 |
| Stage 2 | 1.44 | 2.18 | 5.26 | 18.54 | 0.038 / 0.147 |
| Stage 3 control | 3.59 | 2.99 | 4.81 | 19.09 | 0.064 / 2.385 |

Control total ranged from 210.77 to 259.85 ms, with dispatch at 1.78–7.13 ms.
Peak depth rose from 78 to 311 and residence P95 increased within the old
0.089–3.989 ms range. Selection still costs less than the total spread.
The worker waits to complete entries while the producer holds the queue lock
through identity lookup, backend lookup and registration. A heap would leave
that critical section intact. Preserve the current priority and FIFO rules.

#### Producer breakdown

For each batch subtract collection, producer queue lock wait and the entire
Vulkan lookup from admission. The Vulkan lock wait is inside that lookup.
At 4096 this residual was 121.41 ms in Stage 2, 136.10 ms in the new control,
146.56 ms with the first timers and 147.64 ms with finer timers. Corresponding
admissions were 193.53, 214.89, 218.59 and 220.18 ms. The control residual
range of 127.96–161.22 ms overlaps both instrumented runs. Use measured
values directly. Rescaling to 121 ms would hide probe and scheduling effects.

| Requests | Residual | Key build | RHI reuse | Registration | Dependencies | Material | Submit overhead | Other |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 2.30 | 0.60 | 0.80 | 0.32 | 0.13 | 0.13 | 0.12 | 0.06 |
| 256 | 9.19 | 2.59 | 2.86 | 1.56 | 0.55 | 0.40 | 0.37 | 0.27 |
| 1024 | 38.01 | 11.70 | 11.88 | 7.28 | 2.49 | 1.82 | 1.61 | 1.15 |
| 4096 | 147.64 | 46.10 | 47.48 | 27.39 | 9.70 | 7.40 | 5.95 | 4.27 |

These are independent medians in ms from the finer run. Subtract nested
intervals per sample before taking medians. The columns partition each sample
but their medians need not sum exactly. At 4096 the median counts were
45,056 initializer lookups, 34,973 full key builds, 27,942 Vulkan lookups and
12,288 enqueues. The initializer index reused 10,083 live wrappers. The
compilation index matched 7031 more requests. Vulkan returned 15,654 ready
PSOs. Each measured 4096 batch created exactly 12,288 native PSOs.

- Key construction includes validation (4.06 ms), shader and target fields
  (1.15), vertex elements (23.03), layout (9.73), fixed state (0.80) and
  blend state (6.26). Vertex work includes building the element array (9.41),
  hashing (7.04) and sharing (6.84). The 1024 shared-description sweeps
  cost 4.25 ms inside key construction.
- RHI reuse includes cache locking and interval checks (1.61 ms), weak-index
  pruning (4.89), initializer lookup (8.98), description sizing and key copy
  (3.68), full queue hash (23.15) and compilation lookup and matching (4.25).
- Registration includes wrapper and weak index (5.75 and 8.46 ms), identity
  and compilation state (5.23), ready publication (1.75), cold entry setup
  (1.82), index and queue insertion (2.06) and drain launch (2.33).
  Preparing the previous drain prerequisite takes just 0.03 ms of launch.
- Dependency work includes owned inputs and debug name (3.37 ms), required
  handle retention or optional release (3.79) and the first poll (2.62).
  Later Pump calls and command-list prerequisites are outside admission.
- Material checks and hashing take 1.40 ms, lookup and observer setup 0.77,
  new work 1.59, relock and validity checks 0.18 and cleanup 3.48. Submit
  overhead covers the two passes and calls into RHI outside the cache Get.
  Other includes timer boundaries, return paths and the outer loop.

#### Previous architecture decision (superseded)

UE 5.8 Engine `PSOPrecacheMaterial.cpp` rechecks material requests under
a write lock after a read-side check. `RequestPrecachePSOs` in
`PSOPrecache.cpp` submits descriptions and adds unique required results.
RHI `PipelineStateCache.cpp` computes a precache hash once per
`TryAddNewState` and reuses it across the read check and write recheck.
Durin uses a game-thread manager, weak wrapper index, shared compilation
index and Vulkan LRU. These have distinct lifetime and equality contracts.
Moving collection off thread would also require a shader lifetime review.

Key construction plus queue hashing accounts for 47% of the residual at
4096. The first breakdown also measured 45.19 ms constructing keys and
25.29 ms sizing, copying and hashing. In all 20 measured batches of the
finer run, full producer hash calls equalled queue requests plus backend
lookups. At 4096 those 62,915 calls took 39.22 ms inclusive. The second
hash is inside Vulkan lookup and the first inside RHI reuse. Do not add
this time again or treat it all as recoverable.

The deferred proposal was to test one immutable validated identity carrying its hash from RHI into
backend lookup, with full equality on collisions. Avoid caching a digest on
the mutable public key. Measure lock hold time and check malformed inputs,
reordered layouts, dropped handles and cross-backend consumers. Consider
reusing vertex identity at declaration creation separately. Keep scheduling
unchanged until dispatch exceeds the spread on an isolated lane.

Local `Build/PSOProfile/` contains `control3` with Stage 2 direct probes,
`split3` with the additional `front3.patch` and `deep3r` with `deep3.patch`
instead. `analyze3.py` and `deep3.py` produce the per-batch detail CSV files.
The first deep run timed out waiting for a quiet CPU window and is excluded.

After removing all probes, Release RHIPipelineCreationTests passed 20/20
and RHICommandListTests passed 252/252. The priority test drops the second
promoted handle and reattaches after a later urgent request. It checks
shared completion, priority, FIFO position and native request count.
Uninstrumented ChainScale timed out waiting for CPU quiet after three
rounds in `final3` and before round one in `clean3`. Diagnostic `final3d`
passed all five rounds with 192, 768, 3072 and 12,288 creations at each
respective size. CPU window means reached 98.30%. Exclude these timings
from performance comparisons.

### Stage 2 comparison

Reran Stage 1 (`767f783a2`), direct LRU and a 16-entry search with matched
temporary probes on the Stage 0 machine. Win64 Release DurinEditor used 2048
graphics slots, 256 layouts, a loaded driver cache, validation and Tracy off.
All 15 measured CPU windows passed after warm-up. The GPU was shared, so use
these results for diagnosis. Times are median / maximum ms over five rounds.

| Requests | Stage | Admission | Required | All work | Repeat |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 1 | 3.52 / 9.54 | 8.41 / 9.75 | 8.42 / 9.75 | 0.046 / 0.059 |
| 64 | 2 | 2.77 / 3.34 | 5.05 / 6.06 | 5.87 / 6.94 | 0.038 / 0.127 |
| 256 | 1 | 28.89 / 35.68 | 29.23 / 36.25 | 29.23 / 36.26 | 0.180 / 0.240 |
| 256 | 2 | 12.89 / 13.05 | 13.23 / 13.35 | 13.23 / 13.35 | 0.133 / 0.147 |
| 1024 | 1 | 138.00 / 141.04 | 139.45 / 143.07 | 139.45 / 149.01 | 0.734 / 1.326 |
| 1024 | 2 | 54.36 / 55.58 | 55.92 / 56.84 | 55.92 / 56.84 | 0.614 / 0.694 |
| 4096 | 1 | 481.41 / 496.47 | 494.30 / 504.74 | 504.74 / 519.32 | 2.987 / 3.814 |
| 4096 | 2 | 193.53 / 198.85 | 199.65 / 206.52 | 199.66 / 206.52 | 2.865 / 3.197 |

Medians below pair Stage 1 / Stage 2. Producer wait covers the Vulkan cache
lock. Hit rate uses native hits divided by hits plus misses per round.

| Requests | Producer wait ms | Eviction µs/miss | Hit rate % | Native creations | Backlog |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 0.212 / 0.022 | 10.83 / 0.88 | 0 / 1.03 | 192 / 192 | 184 / 187 |
| 256 | 11.599 / 1.089 | 11.77 / 0.90 | 65.58 / 52.77 | 768 / 768 | 0 / 0 |
| 1024 | 51.432 / 4.198 | 14.63 / 0.89 | 59.38 / 55.02 | 3072 / 3072 | 24 / 0 |
| 4096 | 200.943 / 15.965 | 15.78 / 0.89 | 39.38 / 53.34 | 13472 / 12288 | 1263 / 0 |

At 4096, Stage 1 created 12,335–14,566 PSOs. Direct LRU matched the prior
12,288 unique-key count in every round. This workload still permits recreation
if a caller revisits an evicted key. Native hit rates depend on how many
requests reach Vulkan after RHI coalescing. At 256 and 1024 fewer hits did
not increase native calls. The small 64 backlog change accompanied earlier
admission and faster completion. Required and total gains at 1024 and 4096
exceeded the larger within-run range. Historical Stage 0 totals were 271
and 1681 ms respectively, with 4096 admission at 398 ms under different load.

UE 5.8 VulkanRHI's `VulkanPipeline.cpp` promotes hits to the head and takes
the oldest node from the tail. Durin uses the same order with stable map
nodes. Reserving the tail reads one candidate regardless of capacity.
At 4096 the scan visited 37,357,568 candidates and took 212.55 ms. Direct
LRU visited 12,288 and took 10.94 ms including removal. Searching the oldest
16 for a cache-only owner visited 165,830 and took 12.86 ms. It also created
12,288 PSOs, with 200.86 ms admission and 209.23 ms total. At 1024 its
51.93 ms total overlapped the direct range of 47.30–56.84 ms. With no
observed reuse benefit, keep direct selection. Frame trim shares the order
and removal path while preserving external owners.

At 4096, peak queue depth fell from 1266 to 78, producer queue lock wait
from 15.43 to 2.18 ms and dispatch from 26.77 to 1.44 ms. Direct total
ranged from 192.86 to 206.52 ms. Dispatch is smaller than that spread.
Collection took 32.19 ms and producer work outside collection, queue lock wait and
front-end lookup took about 121 ms. Split that time before changing queue policy.
Worker graphics API calls took 43.80 ms and overlap admission.

Logical native metadata at the last creation rose from 8.94 to 39.24 MB
at 4096 as compilation caught up with admission. A separate lifetime probe
found 39.24 MB at admission and 5.62 MB before close, after close and after
flushing deferred resources in all five rounds. Budget for transient ownership.
These samples measure neither peak allocation nor driver memory.

Local `Build/PSOProfile/` contains raw logs, CSV and ranges for `before2r`,
`tail2` and `window2r`. Use Stage 1 probes for the baseline. For Stage 2 keep
the RHI and test hunks of `before1.patch`, the descriptor hunk of `after1.patch`
and apply `lru2.patch`. Set `DURIN_PROBE_WINDOW=1` only for the search.
`memory2.raw` uses `lifetime2.patch` alone. No probes ship.

Without probes, VulkanRHIIntegrationTests passed 168/168 in both presets.
Debug also passed MeshPSOPrecacheVulkanTests (8/8) and
StaticMeshRenderPreparationVulkanTests (13/13). Release ChainScale timed
out waiting for a quiet CPU window (`release2`). Diagnostic runs passed in
both presets (`finalRelease2`, `debug2`). Both created 12,288 graphics PSOs
in every measured 4096 batch. Release admission and total were 214.60 and
222.25 ms with all five CPU windows above the gate. Exclude these timings
from the matched comparison.

### Stage 1 comparison

Compared `acd2e2699` with its Stage 1 changes on the Stage 0 machine in
Win64 Release DurinEditor, with the same GPU, driver, validation and Tracy
settings, 2048 graphics slots, 256 layouts and a loaded driver cache. Both
runs used diagnostic mode, one warm-up and five measured rounds. The GPU was
shared and all ten CPU windows exceeded the quiet gate. These medians in ms
guide prioritization only.

| Requests | Admission before / after | Required before / after | All work before / after | Repeat before / after |
| ---: | ---: | ---: | ---: | ---: |
| 64 | 3.89 / 4.15 | 14.92 / 8.35 | 15.03 / 9.02 | 0.055 / 0.050 |
| 256 | 11.25 / 31.81 | 43.26 / 33.59 | 53.98 / 33.59 | 0.197 / 0.173 |
| 1024 | 59.88 / 138.02 | 222.71 / 140.01 | 256.64 / 140.01 | 1.049 / 1.168 |
| 4096 | 343.35 / 557.40 | 1482.08 / 579.10 | 1639.58 / 614.54 | 3.385 / 4.169 |

The first warm-up batch created four layouts for four complete descriptions.
All subsequent batches reused them. At 4096 requests the previous 12,288
layout calls took 633 ms. Queue selection fell from 464 to 42 ms and peak
depth from 9834 to 1616. At 1024 selection fell from 21.2 to 0.7 ms.
Eviction is now the largest isolated worker cost at both sizes (50 and
247 ms). The 4096 graphics driver call total was 86 ms.

Admission regressed. At 4096 the producer waited 217 ms for the native cache
lock versus 37 ms before. The worker visited 38.24M victim candidates versus
26.00M. Full second scans when all entries were pinned rose from 408 to 6210.
Producer and worker overlap. Do not add their times. Stage 2 must measure
producer waits, recreations and admission alongside ready and total time.

Graphics creations rose from 12,288 to a median 12,412 at 4096. A separate
run tracking complete keys found exactly 12,288 unique keys in each round.
All 116 additional creations across those five rounds followed eviction of
the same key. The tracking itself changes scheduling. Without probes the
4096 count ranged from 12,288 to 13,974 (median 12,404), with median
admission 551 ms, required 570 ms and total 604 ms. Preserve the distinction
between material request identity and native reuse under pressure.

Logical native metadata at the last worker creation moved from 6.94 to
13.94 MB at 1024 and from 11.15 to 8.68 MB at 4096. These snapshots include
live and pending-release owners and cannot establish peak or driver memory.
Recheck after resource retirement before attributing growth to retained layouts.

The local `Build/PSOProfile/` directory contains raw CTest logs, CPU windows,
CSV and summaries. `before1` and `after1` cover the instrumented comparison.
`before1.patch` captures the baseline probes. Stage 1 uses its RHI and test
hunks plus `after1.patch` for VulkanRHI. `reuse1.raw` adds `reuse.patch` for
key tracking. `finalRelease1` and `finalDebug1` have no probes.

Both final presets passed ChainScale and VulkanRHIIntegrationTests (165/165),
including concurrent graphics/compute reuse, range identity, last-owner
release after both caches evict, and injected shader rejection followed by
retry. Debug also passed StaticMeshRenderPreparationVulkanTests (13/13) and
MeshPSOPrecacheVulkanTests (8/8). Debug 4096 admission and total medians were
8422 and 8451 ms. Native creations ranged from 12,288 to 15,493. The earlier
Debug run used a different load window. Recheck admission under isolation.

### Stage 0 reference

Stage 0 measured the runtime at `f36798ddc` (same Engine tree as `db51bcaec`)
with the new ChainScale fixture. The original post-change revision is unavailable
locally. The earlier historical profile excluded layout creation from its Vulkan
API column.

Windows, Core i7-14700KF, RTX 3090, driver 616.64, Win64 Debug and Release
DurinEditor, Vulkan validation off, Tracy on only in Debug, 2048 graphics slots.
One persistent driver cache loaded, no rejects. Wireframe was enabled. One
descending warm-up preceded five alternating rounds. GPU utilization samples
reached 84% outside the test workload. **Diagnostic only.** The full attribution
runs used diagnostic CPU sampling. Repeat on an exclusive quiet lane before
accepting timing changes.

Release without probes passed the CPU gate. Median times in ms, with the
observed range for all work. Each collection returned 11 descriptions on average.

| Requests | Admission | Required | All work [min, max] | Repeat |
| ---: | ---: | ---: | ---: | ---: |
| 64 | 3.88 | 12.29 | 14.19 [12.38, 20.45] | 0.055 |
| 256 | 14.36 | 51.96 | 60.07 [53.01, 61.35] | 0.215 |
| 1024 | 67.63 | 217.80 | 249.67 [229.86, 261.41] | 1.130 |
| 4096 | 396.65 | 1526.95 | 1676.66 [1466.23, 2056.20] | 3.408 |

Worker medians in ms from separate instrumented runs. Layout and graphics
columns time only the corresponding Vulkan calls. Dispatch includes selection
and dequeue. Eviction includes extraction.

| Build | Requests | Layout | Dispatch | Eviction | Graphics | All work |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Debug | 1024 | 279.14 | 201.75 | 1402.47 | 50.59 | 2383.54 |
| Debug | 4096 | 1155.26 | 3352.42 | 5329.77 | 218.82 | 11956.78 |
| Release | 1024 | 146.46 | 24.01 | 46.34 | 19.07 | 270.99 |
| Release | 4096 | 679.76 | 439.92 | 276.71 | 103.40 | 1680.62 |

Release created 12,288 graphics pipelines and as many native layouts for
4096 requests despite just **four** distinct complete layout descriptions.
The structural cache shares descriptor set layouts, while each PSO creates
its own pipeline layout. At 1024 requests the same four descriptions generated
3072 creations. Queue scans grew from 3.51M to 60.69M and median peak depth
from 2395 to 9880. Removing repeated layout creation may reduce both backlog
and queue selection cost. Reassess before adding scheduling state.

Debug still spends most time selecting victims. The 4096 total ranged from
9.45 to 72.78 seconds. Round 2 had 87% mean pre-round CPU utilization. Keep the
outlier in the distribution. All five full-probe windows in each preset missed
the CPU gate. The earlier CPU-gated Release run with coarser probes also saw
420 ms dispatch and 262 ms eviction at 4096, with 737 ms of backend time still
unattributed before isolating layout creation.

Local artifacts in `Build/PSOProfile/` include `initial.raw` (Release without
probes), `release.raw` (first attribution), `releaseFull.raw` and `debugFull.raw`
(split probes), `split.patch`, CPU windows, reports, CSV and `.summary` files
with per-size medians and min/max. Exclude incomplete CPU-gated attempts
(`debugAttempt`, `split`, `split2`) from distributions.

After removing probes, ChainScale passed in Debug and Release in diagnostic
mode (`cleanDebug.raw`, `cleanRelease.raw`). The 4096 all-work medians were
9728 and 1555 ms respectively. All six complete runs collected 11 descriptions
and created three graphics pipelines per material request on average at every
size. The ordinary Debug `MeshPSOPrecacheVulkanTests` passed 8/8.

### Historical Debug reference

The source machine used Win64 Debug Vulkan. These historical medians guide investigation only.
They are neither portable thresholds nor acceptance evidence for the next run.
Raw samples stay under the original checkout's ignored `Build/PSOProfile/`.

| Material requests | All work before Stage 3 (ms) | All work after Stage 3 (ms) | After, eviction (ms) | Dispatch (ms) | Native lookups (ms) | Graphics API (ms) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 199 | 192 | 129 | 2 | 5 | 4 |
| 256 | 788 | 782 | 517 | 21 | 22 | 16 |
| 1024 | 3027 | 3269 | 2018 | 270 | 86 | 66 |
| 4096 | 11979 | 16077 | 7880 | 4174 | 365 | 270 |

At 4096 requests, admission fell from 10.85 s to 7.23 s and repeat hits from
2.50 s to 40 ms. Peak queue depth grew from 1370 to 5990. The worker scanned
36.6 million queue entries for 12,288 native calls. A 512-slot diagnostic run
reduced eviction selection to 1.69 s and total time to 6.98 s, while native calls
increased to 12,356. Capacity changes also affect reuse and scheduling. Keep
the production graphics capacity at 2048 for all optimization comparisons.

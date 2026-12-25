# UE 5.8 Mesh Draw Pipeline State Plan

Summary: Align mesh draw pipeline identity, ownership and command storage with UE 5.8.

Last reviewed: 2026-12-25

Status: Archived
Completed: 2026-12-25

## Current Status

Stage 9 of the mesh draw cache refactor. The original audit covers Durin
`bfafbbfac` and UE 5.8.0 CL 53629095. Stage 0 completed on 2026-12-25
at `1ea0f1c17`. Stages 1 (9A) and 2 (9B) completed on 2026-12-25.
Stage 3 (9C) completed on 2026-12-25. Stage 4 (9D) completed on 2026-12-25.
The 9D decision supersedes the global 9C serial. A local slot has meaning
only in the pass that assigned it. Synthetic cross-set lists are outside
the pass contract. Cross-pass recording still requires correct rebinding.

9D on `c89302008` plus this change, GTX 1060 6GB. All nine targets
listed below passed on `Win64-Release-DurinEditor` (259/259). On
`Win64-Debug-DurinEditor`, `RendererSceneContractTests` (182/182) and
`StaticMeshRenderPreparationVulkanTests` (13/13) passed with salt checks.
See `Build/MDPS9D/final.raw`, `clean-debug.raw` and their matching XML.
Discarded the preliminary Release report `clean.raw` because restored
timestamps left instrumented objects in place. Verified recompilation
of all three affected files and absence of probes in both final runs.
Engine and Sandbox searches found no retired wrappers or pointer ID
consumers. The [audit](#stage-4-architecture-audit) and
[measurements](#stage-4-qualification) close the remaining gates.

9C on `6bfcf56c1` plus this change, `Win64-Release-DurinEditor`, GTX 1060
6GB. All 259 uninstrumented tests passed in `RendererSceneContractTests`
(182), `RendererSceneVulkanTests` (30), `StaticMeshRenderPreparationVulkanTests`
(13), `EditorGridVulkanTests` (8), `GPUSceneVulkanTests` (1),
`DirectionalShadowBaselineVulkanTests` (4), `WaterSurfaceRenderingVulkanTests`
(4), `MaterialRenderingVulkanTests` (16) and `MaterialShaderReloadTests` (1).
See `Build/MDPS9C/clean.raw` and `clean.xml`. This includes equal-slot
collisions and a live scene reader during growth and slot recycling in
another scene. The [9C measurements](#stage-3-measurement-results) precede
removal of the redundant declaration flag and expansion of the concurrent
test to two scenes. No open 9C blockers.

9B on `4364690bb` plus this change, `Win64-Release-DurinEditor`, GTX 1060
6GB. The full uninstrumented run covered `RendererSceneContractTests` (181/181),
`RendererSceneVulkanTests` (30/30), `StaticMeshRenderPreparationVulkanTests`
(13/13) and `EditorGridVulkanTests` (8/8). See `Build/MDPS9B/clean.raw`
and `clean.xml`. No open 9B blockers.

9A on `53bd31bf7` plus this change, `Win64-Release-DurinEditor`. The full
`RendererSceneContractTests` (181/181), `RendererSceneVulkanTests` (30/30)
and `StaticMeshRenderPreparationVulkanTests` (13/13) passed after removing
the probes. See `Build/MDPS9A/clean.raw` and `clean.xml`. No open 9A blockers.

On `Win64-Release-DurinEditor`, the three [baseline cases](#stage-0-cost-baseline)
passed in each of three instrumented runs. Discarded the initial depth-write
variant after PSO acquisition failed in the color-only fixture. The measured
variant changes front face. After removing the probes, the full
`RendererSceneContractTests` (181/181) and `StaticMeshRenderPreparationVulkanTests`
(13/13, GTX 1060 6GB) passed. See `Build/MDPS0/clean.raw` and `clean.xml`.

The [frame flow plan](../../UE58RendererFrameFlow.md#stage-7-pipeline-id-ownership-and-migration)
selected borrowed pointers to avoid table resolution at submission and to
preserve cross-table matching. Since then, the scene has acquired per-pass
storage and primitives now store only destination indices. This plan supersedes
the borrowed-pointer target and owns the migration to scoped IDs. The existing
[command lifetime](../../../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
and [recording boundaries](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md#required-recording-and-invalidation-contracts)
apply until the corresponding stage lands. Existing frame flow qualification
remains with its owner.

## Goal

The primary goal is architectural alignment with UE 5.8. Scoped pipeline IDs,
per-source persistent references and direct command storage are required
outcomes. Prefer UE's ownership and submission model even when migration
requires coordinated changes across producers, consumers and tests.

Use one `FMeshDrawCommand` representation for direct, bucketed and dynamic
draws. Renderer owns minimal state identity, lifetime and matching. Pass
processors select shaders and construct initializers. The scene owns cached
draws. The RHI continues to own native PSO creation and replay.

| Target | Responsibility |
| --- | --- |
| Persistent table | Intern immutable states across scenes, own their resources and count one reference per published source, including bucket hits. Retire entries after the last reference. |
| Pass-local set | Intern dynamic states for one destination pass and outlive all its readers. |
| `FGraphicsMinimalPipelineStateId` | Encode validity, scope and a stable slot. Keep the ID cheap to copy. Resolve local slots against their owning set. |
| `FMeshDrawCommand` | Carry the ID and draw data. Both `FCachedPassMeshDrawList` and `FStateBucketMap` store this command directly. |
| `FStateBucketMap` | Count sources and enforce the additional static sharing rules. Keep only the selection data needed to distinguish bucket candidates. |
| `FPrimitiveSceneInfo` | Retain compact `FCachedMeshDrawCommandInfo` destinations and release them through the scene's per-pass storage. |

Use strict ID equality for pipeline matching in instancing and recording.
Persistent IDs compare within the shared table. Local IDs compare only within
the same destination set. Equal initializer values in different tables do
not confer identity. Value equality remains the basis for interning.

Preserve deferred shader preparation, separate initializer and acquired fixed
state, per-pass sparse storage, Stage 8 resource ownership and stale-publication
checks. Complete attachments and sample count from the consuming render pass.
Keep CPU IDs out of recorded RHI payloads. Scope excludes native PSO cache
redesign and a general resource generation system.

## UE reference and Durin baseline

UE locations are relative to `Engine/Source/Runtime/Renderer` in the local
5.8.0 checkout. Use the implementation when a comment disagrees with it.

| Concern | UE 5.8.0 | Durin baseline |
| --- | --- | --- |
| Identity | `Public/MeshPassProcessor.h:617–731` packs a 30-bit index, local bit and valid bit. Debug builds can check a salt. | `MeshPassShaderBindings.h` aliases the ID to a pointer. `MeshPassProcessor.cpp` compares effective state on pointer mismatch. |
| Acquisition | `Private/MeshPassProcessor.cpp:433–582` reference-counts persistent entries. The dynamic function inserts directly into the supplied set despite the header's global-first comment. | A process-wide weak index, mutex and periodic sweep serve static publication. A node-based pass set owns dynamic values. |
| Retirement | `Private/MeshPassProcessor.cpp:1975,2121–2158` and `Private/PrimitiveSceneInfo.cpp:791–825` pair one persistent acquisition and release per published source, including bucket hits. | `CachedMeshDrawCommands.cpp` keeps one strong owner per physical draw. A bucket hit only increments the bucket count. |
| Equality | `Public/MeshPassProcessor.h:1323–1370,1993–2007` compares IDs and uses instancing equality for buckets. `Private/MeshPassProcessor.cpp:1225–1266` resolves the state and checks the recording cache. | `MeshDrawCommandInstancing.cpp` checks selection and original `FirstInstance` for storage. Dynamic runs supply their own instance offset. Bucket IDs also affect opaque ordering. |

## Implementation Stages

### Stage 0: Resolve migration blockers and capture the baseline

Record each decision, its evidence and the affected stage here. Report new
blockers with the failing path, impact and proposed resolution before changing
the design. Continue independent work. A blocked ID migration need not delay
the ownership split in 9A.

- [x] **Comparison boundaries.** Trace where one run or recording cache
  can see multiple sets. Exercise equal states within one set, across two
  local sets and across persistent and local storage. Include identical
  local indices with different values. Record grouping, ordering, culling
  runs and bind counts. Identify tests that assume cross-table reuse and
  specify expected changes under strict IDs. Investigate lost reuse first
  through pass organization and the destination that assigns each ID.
- [x] **Selection isolation.** Trace `FactoryKey`, `LayoutKey`,
  `VertexFactoryPass` and `Pass` from shader selection to bucket lookup.
  Record which fields the containing pass determines. Preserve independent
  factory/layout selection and exact static instance offsets. Require a real
  producer and consumer audit before relaxing an isolation rule.
- [x] **Lifetime and concurrency.** Map the last reader for visibility,
  parallel recording, picking, detached builds, replacement, cancellation
  and scene release. Identify where a table can grow or erase during reads.
  Specify stable addresses, synchronization and the release point for each
  source. Introduce deferred retirement only if an overlapping reader requires
  it. Document any need for UE-style freezing with a reproducer.
- [x] **Cost.** Capture comparable direct, heavily shared, unique and mixed
  workloads. Record command and bucket sizes, live states, retained table
  capacity, fixed-state requests, lookups, lock waits, pipeline binds and
  draws. Include replacement churn and a parallel recording case. Record
  revision, preset, workload, sampling window and raw artifact locations
  under `Build/`. Define regression thresholds before switching IDs. Use
  them to gate migration quality. Investigate regressions and optimize the
  UE-aligned implementation first. Any proposed divergence requires a
  demonstrated constraint, alternatives tried and a recorded decision.

Exit when comparison boundaries, ownership accounting and benchmark inputs
are recorded. List any remaining gate against its dependent stage.

#### Stage 0 decisions

**9C comparison.** `MeshDrawCommandInstancing.cpp:225–314,355–405` sorts
cached and generated commands together before grouping adjacent matches.
Opaque ordering uses bucket then input order, translucent ordering uses
depth, primitive, section then input, and shadow preserves input order.
`InstanceCulling.cpp:176–177,247–301` consumes the same runs. A normal
destination can mix persistent draws with its own local set. Two local
sets arise when independent draws share a submission cache, as in
`StaticMeshRenderPreparationVulkanTests.cpp:2775–2795`. The current cache
reset in `MeshPassProcessor.cpp:202–208` checks command list and render
pass only. Keep pass-local generation at the destination. Do not copy
foreign slots to recover merging.

The probe passed four ordered, mergeable inputs A A X A through
`GroupMeshDrawCommands` with culling enabled. A, B and C are each the
first insertion in separate local sets (logical slot zero, since the
baseline uses pointers). B equals A by value, C reverses front face and P
is the persistent equivalent of A. Each group produced one culling run.

| X | Baseline leaders (input / source count) | 9C required leaders |
| --- | --- | --- |
| A | 0/4 | 0/4 |
| B or P | 0/4 | 0/2, 2/1, 3/1 |
| C | 0/2, 2/1, 3/1 | 0/2, 2/1, 3/1 |

Change the local/persistent match expectation in
`FGPUSceneTests.MeshPassDefersDeviceShadersUntilPipelineConstruction`
and cross-set bind suppression in
`FStaticMeshRenderPreparationVulkanTests.SceneFeatureLevelMatchesComponentMaterialAndPSOSelection`.
Keep same-set reuse, equivalent persistent interning and exact replay order.
9C must repeat the logical collision with real equal numeric slots in Release.

**9A selection.** At `1ea0f1c17`, `MeshPassProcessor.cpp` constructs
`Out.Selection` from the factory and processor, checks the shader type and
permutation and verifies the mesh, binding and destination. The deferred
context in `StaticMeshRenderer.cpp:223–261` uses Pass for the relevance bit
and rechecks the live binding and both keys. `StoreCommand` in
`CachedMeshDrawCommands.cpp:115–139` selects the scene's per-pass container.
Keep all four fields through validation. Store only FactoryKey and LayoutKey
in the bucket discriminator. Keep exact draw arguments including FirstInstance
for both draw kinds. Dynamic runs supply their own offset.

The Deferred registrations in `BaseSceneRendering.cpp:198–276` map Sky,
HybridSky, Forward, SortedTranslucency and both water passes to the Forward
factory pass. `GBufferMeshPass.cpp:52–82` and
`DirectionalShadowRendering.cpp:94–127` map GBuffer and ShadowDepth to
GBuffer and Shadow. HitProxy uses Forward without static caching
(`HitProxyRenderer.cpp:248–272`). Thus each cached destination determines
both Pass and VertexFactoryPass. Revisit this if a second mapping can publish
to the same destination. Distinct layouts can collide in the candidate hash
and still require separate buckets (`StaticBucketsRespectPipelineSelectionAndSceneIdentity`).

**9B–9C readers and ownership.** Renderer paths below are relative to
`Engine/Source/Runtime/Renderer/Private` or its `Renderers` directory.

| Boundary | Last use and migration rule |
| --- | --- |
| Detached build and publication | Workers retain inputs and initializers without IDs. `StaticMeshRenderer.cpp:83–99,233–285` joins ranges and checks scene, handle, ID, list, revision and binding. Acquire after validation. A later range may replace the last source behind `LastPipelines`. Keep an independent short pin until hint replacement or merge end if 9B retains it. |
| Replacement and shutdown | `CachedMeshDrawCommands.cpp:68–96` releases old destinations before installing new ones. `Scene.cpp:763–793,979–999` joins publication before reset, invalidation and detach. In 9C, roll back uncommitted acquisitions. For each committed source read its ID before removal, decrement the bucket or erase the direct slot, then release one reference even on a surviving bucket. |
| Visibility and generation | `SceneVisibility.cpp:246,621–641,808` waits for publication and drains frustum work on exit. Each pass has one setup writer. `StaticMeshRenderer.cpp:620–650` and `MeshDrawCommandInstancing.cpp:355–405,471–478` order generation, sort and compaction. Preserve stable local slots through growth and join setup even for empty passes. |
| Recording and abort | `SceneRenderPipeline.cpp:368,399–415` joins failed initialization and waits for GBuffer and cascade recording before publishing results even without statistics. `MeshDrawCommandInstancing.cpp:35–39,84` drains children on unwind or dispatch. Keep the pass and scene alive through the final CPU recording reader. RHI replay uses recorded resources. |
| Picking and detached draws | Picking generates inline into its own pass and retains it through graph execution (`HitProxyRenderer.cpp:118–232`). A copied command borrows its original set or an explicit persistent owner. Re-intern a retained initializer at a new destination. Never reinterpret a copied local slot there. |

Today the persistent mutex covers weak lookup, cleanup and insertion.
Recording reads immutable objects directly. A shared table in 9C can change
from another scene despite a scene-local join. Protect index publication,
lookup and retirement with synchronization, use stable slots and keep the
source or pin live through the last dereference. Resolve by slot during
recording without interning or acquiring fixed states. No overlapping
same-source removal was found that requires freezing. Gate 9C on a stress
test resolving a live slot while another scene grows and recycles other slots.

#### Stage 0 cost baseline

Win64 MSVC `Win64-Release-DurinEditor`, `1ea0f1c17` plus temporary
`Build/MDPS0/probes.patch`. Three fresh processes, one window per case,
no warm-up. `Build/MDPS0/sample1.raw` through `sample3.raw` contain the full
CTest output. Use the matching XML for status only. The three
`RendererSceneContractTests` cases below use the test RHI. All non-time
counters agreed. Lock intervals include clock and uncontended acquisition
overhead. These diagnostic samples establish no GPU or frame-time claim.

- `FGPUSceneTests.StaticSourcesSurviveGrowthHolesAndRepeatedPublication`
  (100–132) published 256 sources then removed and replaced every third
  source twice (86 each round). Each layout used one live pipeline, three
  fixed-state requests, 428 persistent lookups and no submissions. The probe
  requested an owner per publication to exercise the table directly. The
  production neighbor hint bypasses repeated lookups and needs its separate
  9B comparison. Sizes in bytes were command 232, stored draw 272, bucket
  280 and recording cache 208.

| Layout | Direct entries | Buckets | Median total lock acquisition (µs) |
| --- | ---: | ---: | ---: |
| Direct | 256 | 0 | 34.1 |
| Shared (eight first vertices) | 0 | 8 | 33.9 |
| Unique first vertices | 0 | 256 | 33.5 |
| Mixed (odd direct) | 128 | 4 | 34.0 |

- In the same case (140, 200–202, 256), reset left zero live states,
  three weak nodes and eight hash buckets. Inserting 256 distinct line
  widths then replacing 86 yielded 256 live states, 342 lookups and
  1,026 fixed-state requests. After release, zero states remained live
  but 257 weak nodes and 512 hash buckets remained. A fresh local set
  held 256 states in 512 buckets after 256 lookups and 768 requests.
- `FGPUSceneTests.ConcurrentPersistentMissesAcquireOneFixedStateSetPerValue`
  (16) issued 16 gated tasks for two values, with two live states and six
  requests. Total acquisition intervals ranged from 1.8 to 40.6 µs.
- `FGPUSceneTests.ColdParallelDrawRecordingMatchesSerialRangesSourcesAndCounters`
  (513, 600–602) made four persistent and three local lookups with 18
  fixed-state requests during setup. Each mode attempted indices 3–508,
  skipped multiples of 17 and replayed 477 draws in ascending vertex order.
  Complete and open parallel passes (width 4, minimum 64) each bound twice
  for P alone. Serial used A A B P C A then P throughout, with three binds
  today and six expected under strict IDs. Recording made zero intern calls.

**Regression gates for 9C–9D.** Require exact source coverage, ordering,
run and bind expectations above, zero live states after release, and no
extra fixed-state requests or recording-time interning. Investigate any
growth over the baseline command or bucket size. Require retained capacity
to plateau under repeated equal-peak churn. If median aggregate acquisition
time exceeds twice the corresponding storage row, repeat with matched
instrumentation and inspect contention before acceptance. Treat this as a
diagnostic trigger given the observed variance. Compare 9B hint-on and
hint-off results separately. Record the cause and disposition of each miss.

### Stage 1: Separate selection from persistent ownership (9A)

Depends on the selection and ownership baseline.

- [x] Delete `FMeshDrawPipelineKey`. Pass a resolved owner and selection to
  the deferred publisher. Keep binding verification before publication.
- [x] Temporarily pair the strong pipeline owner and command in
  `FCachedMeshDrawCommand`. Derive the borrow once from that owner.
  Direct entries retain no selection. Pass the bucket discriminator only
  to the sharing path and remove fields proven implicit in its destination.
- [x] Move static-only comparison into bucket lookup. Reuse common draw
  comparisons and resolve hash collisions with full equality. Keep dynamic
  equality independent of the static discriminator.
- [x] Migrate fixtures. Cover layout collisions, indexed and non-indexed
  offsets, direct draws, duplicate sources and replacement. Verify identical
  grouping and ordering against Stage 0.

Exit when the key has no consumers and direct entries contain no selection.

**9A results.** Engine and Sandbox have no remaining key consumers. Bucket
lookup uses the same candidate hash and dynamic match as UE's
`MeshDrawCommandKeyFuncs`. Durin additionally checks factory, layout,
original instance offset and persistent identity. The identity guard is
necessary while dynamic matching accepts equivalent states across tables.
Remove it in 9C once strict matching enforces the same condition.

Repeated all three Stage 0 probe cases in three fresh processes
(`Build/MDPS9A/probes.patch`, `sample1.raw` through `sample3.raw`).
Direct entries shrank from 272 to 248 bytes and buckets from 280 to 272.
Command and cache sizes stayed at 232 and 208 bytes. All other non-time
counters matched, including run leaders, 477 ordered draws per mode and
2/2/3 binds. Median aggregate lock intervals in baseline layout order were
20.7, 19.3, 20.7 and 19.5 µs. No timing trigger fired.

### Stage 2: Isolate minimal pipeline storage (9B)

Depends on 9A. Keep the existing identity representation during extraction.

- [x] Move persistent acquisition, local interning, minimal hashing and
  effective equality out of `MeshPassProcessor.cpp` into Renderer-private
  pipeline state code. Share value equality and hashing for interning.
  Preserve existing effective-state matching through 9B so 9C can isolate
  the behavior change from switching command comparisons to scoped IDs.
- [x] Keep local sets owned by their destination passes. Construct fixed
  states only on a confirmed miss. Exercise concurrent persistent misses,
  rehash and lookup with equivalent declarations and layouts.
- [x] Measure the per-pass `LastPipelines` shortcut across replacement and
  range boundaries. Retain it only if it saves meaningful work and its
  lifetime is explicit. Never let a hint bypass a required acquisition.

Exit when processors no longer own table policy and the extracted paths
preserve the Stage 0 lifetime and fixed-state request results.

**9B results.** `GraphicsMinimalPipelineState.h/.cpp` now own state values,
identity, matching and both storage paths. As in UE's local
`GetPipelineStateId`, only the destination set interns dynamic inputs.
The pass checks setup and frame validity. The weak persistent index and
effective-state comparison remain until 9C. Contract tests grew a live
pass to 256 colliding states (768 fixed-state requests), then matched
equivalent declaration and layout objects without another request. A
persistent miss and equivalent hit added three requests. The 16 concurrent
requests for two values still added six. Replacement, last release and
abandoned recording coverage passed.

**Keep LastPipelines for 9B.** Ran
`FStaticMeshRenderPreparationVulkanTests.HiddenStaticMeshPublishesReadyLODsBeforeVisibility`
once per mode in fresh processes with temporary counters in the ordered
merge and table. See `Build/MDPS9B/hint-on.raw`, `hint-off.raw` and
`instrumented-*.cpp` (set `DURIN_9B_NO_HINT=1` to bypass the hint).
Both runs passed. The eight-range publication made 24 locked lookups
instead of 72 with 11 misses in either mode. Nine-range replacement made
24 instead of 75, with one cross-range hit and zero misses. All three
stale batches made zero lookups. This measures avoided table operations
only. Retain one strong reference per pass until the next miss or merge
end. In 9C a hit must still acquire a reference for each published source.

### Stage 3: Introduce scoped IDs and table ownership (9C)

Depends on 9B and resolved lifetime, equality and measurement gates.

- [x] Implement a compact ID and stable, indexable persistent and local
  storage. Reject overflow and invalid lookups. Add debug checks for slot
  reuse and wrong local sets. Exercise growth and reuse while unrelated
  commands remain live.
- [x] Replace the weak index and periodic sweep with table-owned states.
  Follow UE's per-source accounting. Acquire only for accepted publication,
  transfer exactly one reference to each committed destination, and roll
  back failed insertions. Read the ID before erasing a bucket or direct draw.
  Release once per source even when the shared draw survives. Keep bucket
  counts independent of pipeline references and any temporary lookup pins.
- [x] Migrate producers and readers together, including detached preparation,
  static publication, dynamic passes, picking, editor grid, instancing,
  culling and recording state caches. Propagate the owning local set through
  each submission path. Use consistent scoped ID comparison and hashing
  for command matching. Keep static bucket selection and offset checks.
- [x] Scope the recording cache to the owning local set or track the set
  alongside its cached ID. In optimized builds, submit draws from different
  sets through one cache in the same RHI render pass. Verify equal slot
  numbers cannot suppress a required bind, distinct scopes with equivalent
  states rebind, and repeated use of the same scoped ID avoids a redundant
  bind. Update cross-table instancing tests to verify separate runs while
  preserving draw coverage, required ordering and culling results.
- [x] Verify replacement, abandoned tasks, stale packet rejection, reset,
  shader reload, multiple scenes and shutdown. Confirm no outstanding
  persistent references after the final reader and no lookup after local
  teardown. Compare lookup and recording costs with Stage 0.

Exit when the command and recording cache use scoped IDs exclusively.
No weak sweep, long-lived raw pipeline identity or parallel ownership scheme
remains. Keep any transitional wrapper free of resource ownership.

#### Stage 3 implementation decisions

At 9C the scoped ID was a trivially copyable 64-bit value. Its 24-bit slot, local
flag and nonzero 39-bit serial replace the pointer without growing commands.
Unlike UE's narrower slot-only comparison within a local scope, Durin must
distinguish independent sets passed through the same cache in optimized
builds. Instancing compares IDs without encoding resource properties.
One serial identifies a local set or a persistent slot lifetime. Exhaustion
fails before insertion. Resolution rejects a missing or foreign set and
recycled persistent IDs. Lookup indices and stable paged slots roll back
together on failed insertion.

The table owns each persistent state. A counted reference pins the last
match per pass. Copying that reference into publication acquires the
source's own count even on a hint hit. Commit transfers it to the destination.
Removal captures the ID before erasure and releases it even when a bucket
survives. Moved the first 9D task into 9C because the wrapper would otherwise
contain only the command. No extra storage adapter is needed.

#### Stage 3 measurement results

Repeated the three Stage 0 cases in three fresh processes before and after
skipping redundant persistent resolution (`Build/MDPS9C/sample1..3.raw`
and `cached1..3.raw`). Non-time counters agreed across repetitions.

- Direct, shared, unique and mixed layouts each published 256 sources and
  replaced 86 twice. Each made 428 acquisitions and three fixed-state
  requests. The shared bucket still accounted for 256 source references.
  Reset left zero live entries and references. Median aggregate acquisition
  lock intervals were 17.0/16.7/17.9/16.5 µs versus 34.1/33.9/33.5/34.0 µs
  at Stage 0. These exclude separate retains, releases and resolutions,
  so they do not establish an end-to-end speedup.
- Win64 command/direct storage measured 232 bytes versus 272 for the old
  direct wrapper. Buckets measured 256 versus 280 bytes. The recording
  cache stayed at 208 bytes. With 256 unique widths and four rounds of 86
  replacements, acquiring before release grew storage to 264 paged slots
  and 512 hash buckets, then plateaued. The old weak index peaked at 257
  nodes. Empty pages remain until shutdown. Concurrent misses made six
  fixed-state requests for 16 acquisitions of two values.
- All 477 persistent draws retained order with zero recording-time intern
  calls. Complete parallel, open parallel and serial recording bound 2/2/1
  times. Reusing the depth-bias flag reduced shared lookups from 477 per
  mode to 2/2/1 with validation off. A separate serial A A B P C A P
  sequence bound six times versus three with value matching. Equal local
  indices from different sets no longer alias. The wrong set was rejected.
  Changing input 2 of 64 to a foreign local or persistent ID produced
  runs 0/2, 2/1 and 3/61. Restoring one scope restored one run.

### Stage 4: Store commands directly and qualify the migration (9D)

Depends on 9C. Land with 9C if separating the changes would require a
temporary compatibility layer.

- [x] Delete `FCachedMeshDrawCommand`. Store `FMeshDrawCommand` in each
  paged direct list and bucket. Remove obsolete wrapper accessors, pointer
  size assertions and tests tied to `shared_ptr::use_count()`. Preserve
  observable retirement, ordering and resource lifetime checks.
- [x] Search Engine and Sandbox source and tests for retired types, stale
  pointer assumptions and missed callers. Compare final measurements to
  Stage 0 and explain any changes in retained memory, binds and grouping.
  Resolve threshold violations or record an explicit acceptance decision.
- [x] **Final UE 5.8 alignment audit.** Compare the final Durin revision
  with the UE changelist above. Record source locations for type and module
  responsibilities, ID assignment and resolution, persistent and local
  storage, per-source acquisition and release, bucket sharing, instancing,
  recording caches, concurrent access and retirement. Document each remaining
  difference, why Durin needs it and the evidence covering its behavior.
- [x] Update the owning runtime contracts and reconcile the earlier
  [frame flow ownership decision](../../UE58RendererFrameFlow.md#stage-7-pipeline-id-ownership-and-migration).
  Retain historical measurements with their original revisions.

Exit when both storage paths use the same command type, the alignment audit
has no unresolved differences and the following acceptance evidence is recorded.

#### Stage 4 architecture audit

Compared Durin `c89302008` plus 9D with UE 5.8.0 CL 53629095. UE paths
below start at `Engine/Source/Runtime/Renderer`. Durin paths start at
`Engine/Source/Runtime/Renderer/Private/Renderers` unless noted.

| Boundary | UE 5.8 | Durin result and evidence |
| --- | --- | --- |
| Identity and resolution | `Public/MeshPassProcessor.h:615–755,1285,1323–1328` | `GraphicsMinimalPipelineState.h:53–97`, `GraphicsMinimalPipelineState.cpp:40–82,179–189`, `MeshDrawCommand.h:49`. Same 30-bit index, local bit and valid bit. Equality and hashing ignore debug data. Release and Shipping use a four-byte ID. Debug adds a salt for both table reuse and foreign local sets. No global serial in optimized draws. |
| Local ownership | `Public/MeshPassProcessor.h:1847–1910`, `Private/MeshPassProcessor.cpp:560–582`, `Private/MeshDrawCommands.cpp:1081–1118,1555–1556,1716–1767` | `MeshPassProcessor.h:149–209`, `MeshPassProcessor.cpp:108–137,325–404`. The draw-list context supplies one destination pass. Intern once per validated element mask to share the lookup across its elements. Only cached draws enter from outside. Local storage survives the setup and recording joins. Growth, delayed recording and cancellation exercise that lifetime. |
| Persistent storage and concurrency | `Private/MeshPassProcessor.cpp:433–558` | `GraphicsMinimalPipelineState.cpp:84–176`. Paged slots keep resolved objects stable while the hash index grows. UE uses atomic increments on read hits. Durin serializes mutations under one write lock and shares the lookup lock. Ordered publication and the last-match pin limit contention. Concurrent misses test unique creation. A second scene grows and recycles 256 slots while a live reader checks its original state. Reader joins prevent same-source retirement, so no freeze queue is needed. |
| Publication and retirement | `Private/MeshPassProcessor.cpp:1975,2121–2158`, `Private/PrimitiveSceneInfo.cpp:791–825` | `StaticMeshRenderer.cpp:222–261`, `CachedMeshDrawCommands.cpp:40–93,128–161`, `../RendererModule.cpp:158,179`. Deferred work holds initializer values until accepted. Temporary references cover rollback and last-match reuse. Each published source assumes one count and releases it even on a surviving bucket. Replacement, stale packets, reload and shutdown exercise retirement. |
| Storage and sharing | `Public/MeshPassProcessor.h:1943–2011` | `../Scene.h:153–154`, `CachedMeshDrawCommands.h:10–33`, `CachedMeshDrawCommands.cpp:9–39`. Direct slots and buckets store the command itself. Factory, layout and original first instance remain static sharing conditions because one stored draw replays that offset. Separate scene and selection cases verify this. |
| Grouping | `Private/MeshDrawCommands.cpp:501–541,1163–1177`, `Private/InstanceCulling/InstanceCullingContext.cpp:1530–1545` | `MeshDrawCommandInstancing.cpp:225–312,430–458`, `InstanceCulling.cpp:167–177`. Both group within one pass. UE compacts adjacent valid state buckets and checks culling payloads. Its dynamic context sets bucket -1 (`Public/MeshPassProcessor.h:1882–1891`). Durin also compares eligible unbucketed commands so dynamic sources can share an instance run. With 64 inputs the test changes input 2 to another slot of the same set or an equivalent persistent state. Both split 2/1/61, then restoring the original ID yields one run. |
| Recording | `Private/MeshPassProcessor.cpp:1225–1266`, `Private/MeshDrawCommands.cpp:1716–1767` | `MeshDrawCommandInstancing.cpp:326–340`, `MeshPassProcessor.cpp:153–195`. Durin can carry one cache across live passes, so the bind key also borrows the local set address. Persistent hits reuse depth-bias enablement without locking unless validation is active. The ordered mock and Vulkan tests switch equal packed IDs across sets and repeat within a set. No table identifier enters RHI replay. |

The old 9C foreign-slot injection mixed unrelated local sets in one list.
It could only work by assigning global identities to local slots. Test
real collisions at the cache boundary instead. A released persistent ID
can designate another state after reuse in optimized builds. The lifetime
contract requires a live source or pin for every read. Debug diagnoses
misuse without changing packed equality.

#### Stage 4 qualification

Repeated the three [Stage 0 cases](#stage-0-cost-baseline) in fresh
`Win64-Release-DurinEditor` processes using the 9C probes. See
`Build/MDPS9D/sample1.raw` through `sample3.raw` before field reordering
and `sample4.raw` through `sample6.raw` after. The matching XML records
case results. The temporary probe sources remain under `Build/MDPS9D`.
All final non-time counters agreed across runs.

| Win64 bytes | Stage 0 | 9C | 9D initial | 9D final |
| --- | ---: | ---: | ---: | ---: |
| Stored direct draw | 272 | 232 | 232 | 224 |
| Bucket | 280 | 256 | 256 | 248 |
| Recording cache | 208 | 208 | 216 | 208 |

Placing the packed ID beside a 32-bit field and moving the cache flag
into trailing padding recovered the space needed by the set address.
The command itself dropped from 232 to 224 bytes. These sizes exclude
resource allocations and retained table capacity.

- Direct, shared, unique and mixed cases each acquired 428 times, requested
  three fixed states, retained 256 source references and retired all of
  them. Median aggregate lock acquisition intervals were 15.5, 17.0, 16.2
  and 16.4 µs. All passed the Stage 0 diagnostic threshold. This excludes
  separate retain, release and resolution costs. Sixteen concurrent
  requests for two values made six fixed-state requests, with aggregate
  acquisition intervals of 0.6–59.4 µs versus 1.8–40.6 µs at Stage 0.
  Keep the single mutation lock for ordered publication. This variable
  synthetic workload does not establish a frame-time benefit for lock
  upgrades or atomic hit counts.
- With 256 live states, four rounds of 86 replacements plateaued at 264
  slots and 512 hash buckets. The first replacement round reached 1,026
  cumulative fixed requests. Final live entries and references were zero.
- All 477 draws retained replay order with zero recording-time interning.
  Complete parallel, open parallel and serial modes bound and resolved
  2/2/1 times. Switching local sets in A A B P C A P retained six binds
  versus three under Stage 0 value matching. Equal packed numbers from
  distinct sets cannot suppress a required bind. The repeated A still
  reuses its binding.

## Validation and handoff

Follow the [build workflow](../../../Agents/BuildAndRun.md) and
[test workflow](../../../Agents/Testing.md#choose-execution). Select targets by
changed behavior and reuse passing evidence for unchanged inputs.

| Coverage | Targets and purpose |
| --- | --- |
| Storage and identity | `RendererSceneContractTests` and `RendererSceneVulkanTests` cover equality, reference balance, bucket reuse, submission and teardown. |
| Independent consumers | `StaticMeshRenderPreparationVulkanTests` and `EditorGridVulkanTests` exercise destination-local preparation, picking and editor rendering. |
| Frame integration | `GPUSceneVulkanTests`, `DirectionalShadowBaselineVulkanTests` and `WaterSurfaceRenderingVulkanTests` cover culling, bias and mixed passes. |
| Resource replacement | `MaterialRenderingVulkanTests` and `MaterialShaderReloadTests` cover resource invalidation and shader lifetime. |

Record the tested revision, configuration, selected cases, results, reusable
evidence and remaining blockers in Current Status. Use matched optimized
builds for timing comparisons because debug checks change ID resolution cost.
Keep raw reports outside the plan. Validate documentation using the
[documentation workflow](../../../Agents/Documentation.md).

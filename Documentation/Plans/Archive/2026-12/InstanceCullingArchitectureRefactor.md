# Instance Culling Architecture Refactor Plan

Summary: Give each mesh pass one instance submission lifecycle while preserving GPUScene ownership, deferred cross-view batching and independent recording.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Stage 0 completed on 2026-12-26 at Durin
`01712776cd14ac3f603df819594a65f0da999741`. The source audit and existing
Release artifacts establish the [behavior baseline](#behavior-baseline).
[Stage 1](#stage-1-schedule-instance-setup-once-per-mesh-pass) completed on
2026-12-26. [Stage 2](#stage-2-unify-direct-and-gpu-submission-through-pass-contexts)
completed on 2026-12-26. [Stage 3](#stage-3-establish-pass-ownership-and-bounded-graph-borrows)
completed on 2026-12-26. [Stage 4](#stage-4-build-draw-parameters-at-the-consuming-pass)
completed on 2026-12-26. [Stage 5](#stage-5-retire-the-setup-wrapper-and-narrow-the-manager-api)
completed on 2026-12-26. [Stage 6](#stage-6-audit-the-final-lifecycle-and-qualify-the-refactor)
completed on 2026-12-26 against `7ccc4b4de`. All 62 rows match the
refreshed baseline. The 17 Editor targets and cooked Sandbox replay
passed. The final audit below records the coverage and reference version.
No temporary probes or unresolved behavioral differences remain.

This work starts from the [cached command migration](../../UE58CachedMeshDrawCommandCoverage.md#stage-7-architecture-audit).
That plan owns cache coverage and its open exclusive-GPU budget review.
This plan owns instance preparation, graph parameter construction, submission
and retirement. The structural comparison makes no performance claim from
shared-GPU measurements.

## Goal

Make the unit of scheduling, ownership and submission one
`FParallelMeshDrawCommandPass`. Each active pass has one logical context
from setup through recording, including direct-only draws. Renderer chooses
the pass and view. Instance Culling chooses transport and groups compatible
work. GPUScene owns rows. RDG owns graph resources and deferred work.
Keep the pass set as storage for passes and shared inputs.

Keep the public Engine rendering options, material and proxy contracts,
pass ordering and shader ABI stable. New GPU visibility features, new
picking identities, cache eligibility changes and whole-frame scheduling
changes are outside scope. Follow [GPUScene](../../../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
and [frame preparation](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md#required-recording-and-invalidation-contracts).
Update those contracts when implementations land.

## Implementation Stages

### Stage 0: Audit UE ownership and establish the submission baseline

Dependency is the completed functional migration through `01712776c`.

- [x] Trace UE 5.8 and Durin from view registration through retirement.
- [x] Account for every setup argument, stored reference and task dependency.
- [x] Identify migration hazards and assign each to a stage with a regression gate.
- [x] Verify reproducible behavior evidence for primary, auxiliary and failed work.

Exit evidence follows. Paths are relative to each engine's `Source/Runtime`.
Durin renderer filenames refer to `Renderer/Private/Renderers/` unless qualified.
Line references describe the audited revisions.

#### UE 5.8 reference

Local `UE_5.8/Engine/Build/Build.version` identifies 5.8.2 CL 56702186.
The following files are under UE `Renderer/Private/`.

| Boundary | Source and observed behavior |
| --- | --- |
| Family and view registration | `InstanceCulling/InstanceCullingManager.cpp:24–51,99–116` uses scene uniforms and the view data manager. Registered views are flushed before deferred culling. |
| Receiver and shadow | `SceneVisibility.cpp:4721–4806` calls `FSceneRenderer::SetupMeshPass` in `SceneRendering.cpp:5010`. The renderer creates each pass with its view IDs, flags and culling inputs. `ShadowSetup.cpp:2692–2695` supplies shadow-specific options through the same dispatch. |
| Task ownership | `MeshDrawCommands.h:106` embeds the context in the pass task context. `MeshDrawCommands.cpp:1373–1422,1492–1508` moves it into the pass and installs a prerequisite callback that finalizes dynamic primitive offsets. |
| Work selection | `MeshDrawCommands.cpp:1168` invokes `InstanceCulling/InstanceCullingContext.cpp:1453,1523–1537`. Scene counts, runs and multiple instances can request indirect draws independently of identical-command compaction. |
| Graph construction | `BasePassRendering.cpp:1483,1526` and `ShadowDepthRendering.cpp:1255` ask each pass to build its output. `MeshDrawCommands.cpp:1643–1668` delegates to the context. `InstanceCulling/InstanceCullingContext.cpp:670–759,989` either adds a deferred batch while open or synchronizes setup for immediate construction. |
| Recording and cleanup | `MeshDrawCommands.cpp:1625,1754` submits ranges through `InstanceCulling/InstanceCullingContext.cpp:1727`. The pass destructor checks that its task event has been released at `MeshDrawCommands.cpp:1562`. |

Adopt pass ownership and separate setup from output construction. Durin
retains its upload boundary, one registered view per current receiver or
cascade, separate direct ID streams and phase-local merging. UE stereo,
HZB and hierarchical queries do not justify adding unused parameters.

#### Durin call chains

1. `SceneRenderPipeline.cpp:313–369` creates the graph, graph-owned
   `FInstanceCullingResources` and manager in `ExecuteFamily`.
   `BeginInitViews` starts publication, visibility and caster work.
   `EndInitViews` at lines 230–307 consumes receiver selections and each
   enabled cascade. `StaticMeshRenderer.cpp::BuildMeshPasses` appends
   borrowed commands and schedules fallback generation and ordering via
   `FParallelMeshDrawCommandPass::DispatchPassSetup`.
2. Once all dynamic rows exist, `GPUSceneDynamicContext.Upload` freezes
   the family upload. The renderer sets scene uniforms, resolves view
   resources and borrows one `FInstanceCullingSetup` for the setup loop.
   `SetupMeshDrawCommands` at lines 88–115 registers the receiver with its
   main frustum and each enabled cascade with its caster view. It chooses
   Forward or GBuffer and calls `SetupPass` once per receiver set and once
   per cascade set.
3. `InstanceCulling.cpp:219–274` snapshots the view, reads scene capacity
   and admits an optional GPU context. GBuffer alone requests visibility.
   Forward and ShadowDepth can use indirect transport without visibility.
   Capability, limits or resource failure can leave the pass direct.
   Empty GBuffer still participates in policy and no-work accounting.
4. `MeshDrawCommandInstancing.cpp:284–333` validates the submission and
   walks **all** entries. Only the matching entry gets the GPU context.
   Each pass chains its own instance task. `InstanceCulling.cpp:276–461`
   groups draws, allocates eligible argument slots, compacts admitted runs
   and appends direct IDs in order. `SetupDrawCommands` returning false
   means no generated GPU work. Invalid direct ID preparation fails setup.
5. `AddBatch` queues the selected destination. `SceneRenderer.cpp:138–164`
   calls the manager's `BuildRenderingCommands` for the receiver phase
   before base passes and separately for ShadowDepth before shadow use.
   `MeshPassProcessor.cpp::UploadInstanceIds` joins just the selected pass
   and consumes its direct IDs. `InstanceCulling.cpp:587–703` records stats,
   merges compatible views within limits, schedules packing, declares
   compute and exposes exact visible-ID and indirect-argument ranges.
6. `MeshDrawCommandInstancing.cpp:102–228` records serial or parallel
   ranges. A context uses `InstanceCulling.cpp::SubmitDrawCommands`.
   Without one the pass submits visible draws directly. A generated stream
   requires successful dispatch. A failed indirect group cannot draw only
   its leader as a fallback.
7. `SceneRenderPipeline.cpp:353–397,511–521` executes the graph on success,
   calls `RegisterGraphUse` even after early setup failure and waits for
   relevant recordings before publishing view results. `GPUSceneRendering.cpp:73–110`
   commits the pending update, counts recorded uploads and releases dynamic
   allocations at submission destruction. Native replay may outlive CPU owners.

| Additional route | Current preparation and consumption |
| --- | --- |
| Receiver siblings | The set walk prepares direct streams. `BaseSceneRendering.cpp:128,155` uploads Sky or HybridSky independently. `SceneColorRendering.cpp:34` consumes SortedTranslucency. `SingleLayerWaterRendering.cpp:207–208` consumes separate depth and shading streams. |
| Standalone capture | `Renderer/Private/Resources/EnvironmentLightingResources.cpp:105–190` passes publication to six gathers, builds each face, uploads the shared scene once, dispatches direct setup per face without merging, uploads IDs before timing, records sky draws and checks all faces after graph use. |
| Editor picking | `HitProxyRenderer.cpp:165–172,243–289` gathers with publication, prepares direct IDs without cross-source merging, resolves per-source uniform ranges, calls `Visible.SubmitDraw` with `DrawUniform`, records overlays and checks graph use before readback. Overlay-only requests need no scene pass. |
| Synthetic tests | `EngineTests/Private/MeshDrawCommandTestSupport.h` starts both setup steps for synthetic inputs. `GPUSceneTests.cpp` also drives manager registration and batch construction directly. Preserve low-level failure injection without adding a second production path. |

#### Ownership and parameter matrix

`FInstanceCullingSetup` is a stack borrow in `EndInitViews`. The setup
task captures pass state, submission and scalar decisions. It must never
capture this wrapper or a reference to temporary options.

| Current input or state | Owner and last use today | Target responsibility |
| --- | --- | --- |
| `Manager` | Graph allocation. Borrows graph, scene uniforms and graph-owned shader resources through graph work. | Family capabilities, view registry and compatible deferred batches. |
| `Submission` | `FSceneRenderer::GPUSceneDynamicContext` or auxiliary local owner. Pass set borrows its exact identity through setup and uploads. | Bind once to the submission domain. Reject a different context even for the same GPUScene. |
| `Options` | Family owns policy. Setup reads merge, indirect, visibility and async flags. | Snapshot required policy values before dispatch. Keep native range eligibility independent. |
| `Draws` | View or cascade owns `FMeshDrawCommandPassSet`. Entries own stable passes. The set retains dynamic work, materials and sources. | Enumerate existing entries once. Only the selected pass mutates its command and instance state. |
| `Pass` | Renderer chooses a phase. Each entry already stores its immutable pass type. | Derive type from the entry at dispatch. Retain explicit phase selection at the coordinator. |
| `ViewId` | Manager indexes a shared immutable view snapshot. The context retains it during packing. | Renderer selects the registered view. Bind once with stable storage across registry growth. |
| `Output` | Resolved receiver or cascade owns draw parameters. Deferred batches borrow the destination until graph declaration. Auxiliary parameters live in RDG storage. | Supply the destination at pass graph construction. Keep addresses stable until ranges are installed. |
| `Stats` | View observation owns counters. Cascades contribute to shared shadow totals. Deferred and compute callbacks borrow them. | Reduce pass-local observations exactly once into the owning view. Avoid worker writes to shared totals. |
| `bObserveVisibility` | GBuffer stats policy requests a copyable argument buffer before graph declaration. | Freeze observation requirements before allocation. Queue readback only for eligible recorded work. |
| Context and merged inputs | Pass and merged batch share the context. It borrows the manager and scene parameters. Deferred batches hold raw pointers to the set, stats and output. | Pass owns context. Graph owns compact work or borrows it under a proven join. No manager access after graph retirement. |
| Readback | `GBufferRendering.cpp:164–171` captures the context and borrows resolved meshes and graph. `MeshDrawCommandStats.h:71–94` copies expected arguments during the RDG copy pass. | Keep that copy boundary. The pending query owns expected values and RHI readback only. |

#### Task dependencies and migration hazards

| Producer | Required edge and consumer | Failure or cancellation |
| --- | --- | --- |
| Publication and visibility | Relevance consumes published slots. Per-pass generation and ordering may overlap family upload. | Failed initialization joins outstanding publication. Pass destruction drains generation before shared inputs are destroyed. |
| Pass ordering and uploaded scene | Both precede instance setup. Small ready work runs inline. Otherwise `Graph.AddSetupTask` chains the prior task with the Execute wait point. | Pass destructor waits for its last task. `MeshDrawCommandPassSet.h:121–137` declares entries last so they drain first. Preserve this for auxiliary locals destroyed before the graph. |
| Instance setup | Per-pass ID upload waits for ordering and compaction. A phase may need peer counts before allocating exact merged ranges. | Do not join unrelated phases or all sibling passes. The const upload method moves IDs out of an entry. Repetition can silently consume an empty stream. |
| Deferred packing | `DeclareBatch` schedules `MergeBatches` at the Resources wait point. Buffer sizes, uploads and range callbacks depend on packed offsets. Compute precedes draws consuming generated IDs and arguments. | `RenderCore/Private/RDG/RDGParameters.cpp:733–754` drains abandoned setup and can defer recorded graph destruction. Graph callbacks must not rely on the lifetime of a stack wrapper. |
| Draw recording | GBuffer draw precedes the readback copy. Results require recorded draws and successful dispatch. Parallel readers finish before input retirement. | Suppress invalid feedback. Cancel empty reads. Retain no CPU pass ownership through GPU completion. |

Three constraints govern the order of work.

1. A naive per-pass loop around today's `SetupPass` repeats the entire
   set walk. Split enumeration first, including non-primary and empty cases.
2. `InstanceCulling.cpp:719–725` forwards only pass parameters for a
   direct draw inside the GPU path. Picking supplies a different uniform
   per source. Preserve the late binding explicitly before routing direct
   draws through a common context. Also preserve direct draws that consume
   GPU-generated IDs without indirect arguments.
3. Shared ownership currently extends context storage without extending
   manager or scene lifetime. Replace callback dependencies and prove
   cancellation safety before switching ownership. Preserve phase-level
   compatibility checks and delayed resource sizing when moving output
   construction to passes.

#### Behavior baseline

Rechecked the ignored `Build/CachedCoverage7/` artifacts on 2026-12-26.
They cover the exact runtime and test inputs committed in `01712776c`.
This stage changes documentation only. Under the [test reuse policy](../../../Agents/Testing.md#choose-execution),
`editorFinal.xml` covers 20 Win64 Release DurinEditor targets and `game.xml`
covers `CookedWaterBodiesDemoVulkanTests` using the Stage 1 Sandbox cook.
Both report zero failures, skips and disabled targets. No new build was needed.

For the counts run use `MaterialRenderingVulkanTests` case
`FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`
with `DURIN_MESH_WORK_COUNTS=1`, an absolute `DURIN_MESH_COVERAGE_FILE`,
timing off and the [Stage 0B layer settings](../../UE58CachedMeshDrawCommandCoverage.md#0b-release-measurement-receipt).
`counts.xml` passed and all 62 rows of `final.csv` match `pass.csv` byte for
byte. The temporary selection trace was removed before the final run.
These are per active pass. The Unlit control has no shadow submissions.

| Workload | Hits / builds | Native submissions and candidates |
| --- | --- | --- |
| Dense ISM, 64 rows | 1 / 0 | One draw with merging on or off. Indirect allowed gives one indirect, disabled gives one direct. GBuffer visibility on tests 64 candidates. |
| Local material control | 64 / 0 | 64 direct draws. |
| Two winding groups | 2 / 0 | Two indirect draws for 48 active rows. |
| Dense plus dynamic provider | 1 / 1 | Two indirect draws, 67 GBuffer candidates. |
| Dense plus 64 fresh rows | 1 / 64 | GBuffer has 65 indirect draws and 128 candidates. Shadow has 64 direct and one indirect. |

`scene3.csv` and `scene4.csv` each contain 2,160 samples. Both peak at
1,108 reported transient culling bytes. Each `family3.csv` and `family4.csv`
contains 120 two-eye samples with one source and one indirect draw per eye.
See the [Stage 7 measurement receipt](../../UE58CachedMeshDrawCommandCoverage.md#stage-7-workload-results)
for independent CPU, GPU and memory definitions. Shared-GPU times remain
diagnostic. Compare equivalent workloads and controls before claiming speedups.

The following `GPUSceneVulkanTests` cases are regression anchors in
`Engine/Tests/Native/EngineTests/Private/GPUSceneTests.cpp`.

| Existing case | Property to preserve |
| --- | --- |
| `PassSetRequiresMatchingSubmissionEvenWithinOneScene` | Submission identity and missing owner rejection. |
| `RegistrationDefersReceiverWaitAndGBufferLeavesCascadesPending` | Registration returns before setup completes. Receiver consumption leaves shadow work pending. |
| `GBufferUploadsDirectIdsBeforeSameViewTranslucencySetupCompletes` | No sibling barrier during ID upload. |
| `ShadowDirectIdsFollowUnsortedCommandOrder` and `SkyAndForwardOwnIndependentInstanceStreams` | Ordered caster IDs and distinct direct streams with local offsets. |
| `CullingDrawParametersResolveDeclaredRangesAndOffsetsOnce` and `InstanceIdUploadsRetainPendingReadersAndSkipCulledWrites` | Exact byte ranges, retained readers and recorded-write accounting. |
| `InstanceCullingViewsOwnIndependentGraphsAndSurviveCancellationAndAllocationFailure` | Empty, merged, cancelled and failed graphs remain isolated. |
| `AbandonedParallelRecordingDrainsPipelineReadersDuringUnwind` | Early unwind drains outstanding recording. |

### Stage 1: Schedule instance setup once per mesh pass

Depends on Stage 0. Make one entry the dispatch unit.

- [x] Separate set enumeration and submission validation from context admission.
  Migrate receiver, cascade, capture and picking callers and synthetic helpers.
  Preserve empty GBuffer accounting without creating unrelated entries.
- [x] Bind pass identity from the entry and pass immutable view and policy
  inputs. Keep dynamic upload before instance setup and preserve overlap
  with ordering. Add duplicate-dispatch detection before launching a task.

Exit when mixed receiver sets schedule each active entry exactly once,
only the primary entry receives the current GPU policy, and empty and
direct-only sets behave as before. Run the submission, independent-stream
and delayed-task anchors plus sky, water and picking integration cases.

#### Stage 1 implementation and verification

Rechecked UE 5.8.2 `SceneRendering.cpp:5010`, `ShadowSetup.cpp:2692–2695`
and `MeshDrawCommands.cpp:1373–1422`. UE dispatches a specific pass with
its own context. Durin keeps the dependency on a completed family upload
before scheduling instance work. The Stage 0 call chains above describe
the baseline.

- `FSceneRenderer::SetupMeshDrawCommands` validates each submission and
  explicitly iterates existing entries. It preserves empty GBuffer
  accounting. Only the primary pass goes through `AdmitPass` and deferred
  registration. The admission helper no longer owns submission dispatch
  or output registration. Direct siblings prepare independently.
- The set-wide instance dispatcher is gone. Sky capture and picking
  address only Sky and HitProxy respectively. Synthetic fixtures start
  generation before dispatching their entries.
- `FParallelMeshDrawCommandPass::DispatchInstanceSetup` rejects a mismatched
  context before taking ownership. A scheduling-thread flag rejects
  repeats even while the predecessor is blocked. The completion flag
  remains task-owned. The task borrows the submission and captures merge
  policy and capacity by value.
- The GPUScene tests hold dynamic generation pending, retry after inline
  completion, reject a foreign pass context and verify that starting
  Forward leaves Sky's ID offset untouched. Existing delayed consumers
  continue to verify independent receiver, translucency and cascade waits.

Validation on 2026-12-26 over `34d424ef6` used Win64 Release and the
Stage 0 counts configuration. Under `Build/InstanceCulling1/`,
`editor1.xml` covers 14 targets for GPUScene, scene contracts, rendering,
shadows, water, sky, viewport and Sandbox. `consumers.xml` adds
`EditorGridVulkanTests` and `MeshPSOPrecacheVulkanTests`.
`game1.xml` covers `CookedWaterBodiesDemoVulkanTests` using the same
Sandbox cook. All passed without skips. The focused material run
(`counts1.xml`) produced 62 rows in `final.csv`, byte-identical to
`Build/CachedCoverage7/final.csv`. Timing was outside this stage.

### Stage 2: Unify direct and GPU submission through pass contexts

Depends on Stage 1. Give every active pass a lightweight context.

- [x] Represent transport, compaction, visibility and observation independently.
  Keep direct-only state free of unused GPU allocations. Move the null-context
  recording branch into the common submission decision.
- [x] Preserve geometry first-instance offsets, ordered CPU fallback, direct
  draws using generated IDs and indirect argument mapping. Carry per-source
  picking uniforms through direct recording. Keep overlays separate.
- [x] Test policy disabled, unsupported capability, missing resources, partial
  budget admission and failed dispatch as distinct outcomes.

Exit when the workload table matches across merge and indirect controls,
failure never replays a compacted leader, and remapped picking IDs, pixels,
shadow order and source counts match the independent reference. Include
`StaticMeshRenderPreparationVulkanTests` and `ViewportTests`.

#### Stage 2 implementation and verification

The UE 5.8.2 reference is `MeshDrawCommands.cpp:1625,1754` and
`InstanceCulling/InstanceCullingContext.cpp:1523–1537,1727–1790`.
UE evaluates indirect requirements separately from command compaction
and selects the argument buffer per draw. Durin keeps its CPU ID stream
and optional generated stream. Both now pass through one recording loop.

| Decision | Owner and invariant |
| --- | --- |
| Transport | `AdmitPass` checks policy, RHI limits and shader availability in order. A direct context has no generated work allocation, manager borrow or argument table. Auxiliary passes also get a direct context. |
| Compaction | `PrepareSubmission` applies the pass merge option. `NeedsIndirect` reads source metadata without rewriting it. Native ranges keep their own arguments with merging or visibility off. Budget rejection retains ordered CPU IDs. |
| Visibility | A generated stream may supply direct IDs, fixed-count indirect arguments or visibility-tested indirect arguments. The final draw index maps to its own argument or the direct sentinel. Failed dispatch rejects generated work with the full source count. |
| Observation | The context freezes the eligible readback request during admission. Merged allocation and GBuffer feedback consume that decision. Recording still validates dispatch and pass completion. |
| Recording | `Draw` delegates to `SubmitDrawCommands` for serial and parallel ranges, including both water passes. Direct draws keep their ID offset and per-source uniform span. Hit Proxy uses a single source per command and leaves overlays outside the mesh path. |

The synthetic recording fixture now installs the direct context when
publishing completed commands. Its former shortcut bypassed instance
setup and triggered the new invariant. Shared ownership still covers
merged recording and visibility callbacks until Stage 3.

Validation on 2026-12-26 over `b20304b06` used Win64 Release. Under
`Build/InstanceCulling2/`, `final.xml` covers all 16 Stage 1 Editor targets,
including picking remaps, reference pixels, shadow ordering, partial
budget fallback and source totals. The contract tests distinguish disabled
indirect transport, unsupported RHI and missing compute shader. They also
reject a 64-source generated direct draw before dispatch. The Game replay
used the same Sandbox cook (`game.xml`). All targets passed without skips.
The Stage 0 focused run (`counts.xml`) produced 62 rows in `final.csv`
identical byte for byte to `Build/CachedCoverage7/final.csv`. No timing
measurements were taken.

### Stage 3: Establish pass ownership and bounded graph borrows

Depends on Stage 2. Give the pass sole ownership of its context.

- [x] Inventory every deferred pointer and capture again. Move needed packing,
  dispatch and feedback data into graph storage or prove a bounded borrow
  through the last reader. Keep immutable view data stable during registration.
- [x] Separate recording completion from GPU readback completion. Remove
  context `shared_from_this()` and shared context ownership only after
  merged callbacks, tests and observation paths stop extending its lifetime.
- [x] Exercise immediate and delayed setup, multiple graphs, destruction
  before execution, resource allocation failure, asynchronous graph cleanup
  and pending readback after pass retirement.

Exit when owner probes show no retained pass or context after the last CPU
reader, no graph callback reaches retired state and valid queries resolve
after retirement. Run cancellation and unwind anchors with observation on
and off. Preserve GPUScene generation rejection and retry behavior.

#### Stage 3 ownership and last readers

UE 5.8.2 moves the context into the mesh pass task at
`MeshDrawCommands.cpp:1422`. Its setup callback waits for pass ordering at
1492–1508. Recording borrows the context at 1570–1625. Deferred registration
in `InstanceCulling/InstanceCullingContext.cpp:728` passes a pointer to
`InstanceCullingMergedContext.cpp:162–193`. Merge waits for asynchronous
setup before reading each context at 30–64. Durin keeps the same single
owner and puts the inputs needed by delayed merge into RDG storage up front.
This permits an auxiliary owner to retire after its last CPU reader even
when a graph is abandoned or recorded storage is deleted asynchronously.

| Data or capture | Owner and last permitted reader |
| --- | --- |
| Pass context, final argument indices, source commands and direct IDs | Dispatch moves a unique context into the matching pass. Rejection leaves ownership with the caller. Setup borrows the submission after upload and ordering. Pass destruction waits for setup. ID upload consumes the direct stream. Serial and parallel draw readers require the pass through recording. |
| Worker inputs | The context snapshots device limits and the scene uniform binding. The builder pointer identifies its graph. Each registered view has a separate immutable graph allocation. Table growth cannot invalidate a worker's view. No setup task reads a manager. |
| Deferred registration | The manager borrows the set, output and view telemetry. Phase build joins the selected pass via ID upload. Declaration installs buffer handles and clears the output pointer. An abandoned registry destroys entries without dereferencing them. Stage 4 moves output construction to consumers. |
| Merge and upload | RDG owns per-pass load balancers, results, merged entries and bytes. The Resources task rebases view offsets. Size, upload and interval callbacks borrow stable graph objects. Compute reads graph scene parameters and shader state from the graph-allocated family resources. It publishes dispatch status into the result. |
| Telemetry and recording | View counters live through compute recording. Pass workers borrow commands and statistics. `FParallelCommandListSet` drains abandoned recording and `FinishViews` waits for base and cascade recording before publication. A graph destructor drains abandoned setup. Deferred deletion only releases storage. |
| Visibility | GBuffer copy borrows the graph result, builder and view observations through copy recording. The pass dependency and recording wait gate publication. The query owns expected arguments and RHI readback after the copy. No query retains a mesh pass, manager or context. |

The probe destroys the pass, manager and scene wrapper before graph
compilation or execution. A second probe tracks pass pipeline layout and
graph storage independently. Both expire while a simulated RHI readback
is pending. Completing it reports 64 visible of 128 candidates. Vulkan
coverage independently exercises actual compute and feedback. Abandonment
and parallel recording unwind run with observation enabled and disabled.
Compile budget rejection, physical allocation failure and dispatch failure
are distinct. The allocator treats missing physical backing as fatal.
The death test rejects the indirect buffer in a child process. The parent
exercises a fresh graph after compile rejection and verifies failed dispatch
without replaying a leader.

Validation on 2026-12-26 over `ead3f9077` used Win64 Release. Under
`Build/InstanceCulling3/`, `editor.xml` covers the Stage 2 targets plus
`RenderContractTests` for asynchronous RDG cleanup, 17 targets in total.
`allocation.xml` reruns `RendererSceneContractTests` after adding the
physical allocation death test. `game.xml` covers the cooked Sandbox replay.
All passed without skips. The focused material run (`counts.xml`) produced
62 rows in `final.csv`, byte-identical to `Build/CachedCoverage7/final.csv`.
No timing measurements were taken.

### Stage 4: Build draw parameters at the consuming pass

Depends on Stage 3. Separate graph authoring from setup.

- [x] Give the pass one output construction operation. Supply draw parameters
  at graph construction and remove output pointers from setup. Make direct
  ID consumption explicit and detect duplicate construction.
- [x] Preserve receiver and shadow phase boundaries. Collect compatible
  contexts across views before sealing a phase. Keep size limits, exact
  subranges, async eligibility, predeclared readback usage and fallback.
- [x] Migrate direct sibling and auxiliary uploads. Keep six face transfers
  ahead of the sky timing interval and preserve overlay-only requests.

Exit when delayed peers only block a phase that needs their sizes, exact
ranges resolve once, and graph captures show compatible batches still merge
while incompatible or over-limit batches split. Test duplicate and late
registration, no-work phases and graph abandonment.

#### Stage 4 graph contract and verification

UE 5.8.2 calls the mesh pass at `BasePassRendering.cpp:1483,1526`
and `ShadowDepthRendering.cpp:1255`. `MeshDrawCommands.cpp:1643–1668`
guards construction and delegates to the context. In the deferred path,
`InstanceCulling/InstanceCullingContext.cpp:715–730,1037–1067,1140–1151`
publishes shared buffer handles while callbacks defer element counts and
uploads. UE also supplies a destination to its deferred batch. Durin can
use RDG range handles directly and keep no pointer to that destination.

The earlier manager contract combined three operations. They now have
separate deadlines.

| Operation | Inputs and deadline |
| --- | --- |
| Register | After dispatch, only generated work registers a mesh pass, counters and queue policy. Registration does not wait, upload IDs or see a draw destination. Each phase accepts a participant once. |
| Seal | Before base or lighting work, seal just the receiver or shadow phase. The manager joins generated participants to split by scene, visibility mode, queue policy and device limits. It combines readback usage before declaring shared buffers. Empty phases produce no work. Registration and sealing then close. |
| Build | The consuming feature supplies the real raster parameters to `FParallelMeshDrawCommandPass::BuildRenderingCommands`. Direct-only work joins just that pass. The pass consumes the upload owner once and the context binds generated handles. Foreign graphs, premature generated builds and duplicates fail. No pass set or cascade stores a staging destination. |

Device limits affect which shared buffer a pass refers to. Byte intervals
within that buffer can resolve later. Durin's `RDG.cpp:502` supports deferred
ranges and `RDGCompile.cpp:1480` joins Resources tasks before resolution.
The merged graph record publishes range handles independently of raster
parameters. Packing, upload callbacks and exact subranges stay deferred.
The pass borrows the dynamic submission through its direct upload or
abandonment. No graph callback uses this borrow.

Forward prepares its IDs before the sky raster pass. All cascades queue
transfers before the shadow timer and all six standalone sky faces precede
their timer. GBuffer, hybrid sky, sorted translucency, both water passes
and picking use the same build operation. Overlay-only picking bypasses
mesh setup. Optional consumers use a lookup that never creates a late pass.

Validation on 2026-12-26 over `ce0362578` used Win64 Release.
`Build/InstanceCulling4/editor.xml` covers the 17 Stage 3 Editor targets.
The contracts exercise empty phases, delayed peers, duplicate and late
registration, premature and cross-graph construction, repeated consumption,
abandonment and independent receiver and cascade work. Captured graphs
verify shared handles and byte intervals across compatible views and splits
at queue, group and storage boundaries. `game.xml` covers the cooked Sandbox
replay. All passed without skips. The focused material run (`counts.xml`)
produced 62 rows in `final.csv`, byte-identical to
`Build/CachedCoverage7/final.csv`. No timing measurements were taken.

### Stage 5: Retire the setup wrapper and narrow the manager API

Depends on Stage 4. Leave cross-view coordination in the manager.

- [x] Move capability and resource admission behind the manager API. Keep
  view selection in the renderer and per-pass decisions in the context.
  Remove `FInstanceCullingSetup`, its friend access and redundant pass IDs.
- [x] Separate observation requirements from counter reduction. Preserve
  GBuffer readback eligibility and per-view aggregation across cascades.
  Eliminate alternate production setup paths and migrate all callers.

Exit when no setup call bundles a pass set, phase ID, output, mutable stats
and a readback switch. Verify resource preparation reuse, empty-view totals,
observation parity and absence of new renderer dependencies in Engine.

#### Stage 5 implementation and verification

The older ignored Stage 4 CSV was unavailable. Before editing, the Stage 0
counts case on `400a47e75` produced 62 rows in
`Build/InstanceCulling56/baseline.csv` (Win64 Release DurinEditor,
Tracy off, both layer exclusions, timing off). This comparison includes
the Generic and UnCulled split, wrapped dispatch and staging changes in
`94feefba4`, `c0321f330` and `d01234671`. It isolates the admission change
from those earlier optimizations.

The manager snapshots indirect support with its device limits and owns
lazy kernel preparation. Only contract fixtures can force generated work
without shaders. The renderer selects the view, accumulates the returned
admission once and transfers the context. The phase supplies its name
during declaration, so the merged graph record no longer stores a pass ID.
Engine and Sandbox require no new dependencies. The source and test audit
found no remaining setup wrapper or public bypass.

Win64 Release verification used the source and tests in this Stage 5
commit. Under `Build/InstanceCulling56/`, `editor.xml` passed 17 targets
with no target skipped. Admission tests check empty views, disabled
indirect draws, unsupported hardware, missing shaders and the sum of
three cascades. The material suite used `DURIN_WRAPPED_DISPATCH_CSV`
to exercise kernel reuse and observation on and off across 65 views.
The separate counts run (`final.xml`) matched the refreshed baseline
byte for byte. The cooked Game replay also passed. Stage 6 records the final audit.

### Stage 6: Audit the final lifecycle and qualify the refactor

Depends on Stages 1–5.

- [x] Repeat the UE comparison, ownership matrix and task audit against final
  symbols. Document intentional differences and update runtime contracts.
- [x] Compare all 62 count rows by scenario, route, options and pass. Require
  equivalent IDs, pixels, ordering, submission counts and cache work. Explain
  any changes in allocations, graph shape, CPU costs and GPU spans separately.
- [x] Reconcile coverage for the final inputs. Include the GPUScene anchors,
  renderer contract and Vulkan suites, material, shadow, sky, water, picking,
  viewport and Sandbox consumers. Qualify the cooked Game path because shared
  renderer lifetimes also run without editor observers.

Exit after resolving every unexplained difference, removing temporary probes
and recording final evidence and follow-up ownership in Current Status.
Use the [build workflow](../../../Agents/BuildAndRun.md) and [test workflow](../../../Agents/Testing.md)
for affected targets and presets. Reuse passing results for unchanged inputs.
Keep raw reports under `Build/`. Follow the [plan lifecycle](../../AGENTS.md#status-maintenance).

#### Final ownership and task audit

The local Windows installation reports UE 5.8.0 CL 53629095. Stage 0
records 5.8.2 separately. The following comparison uses the installed
Renderer private sources. Both versions use the same ownership boundaries
at the points checked.

| Boundary | UE 5.8.0 | Durin at acceptance |
| --- | --- | --- |
| Family and views | `InstanceCullingManager.cpp:49,99` registers views and starts deferred work. `SceneRendering.cpp:5102` and `ShadowSetup.cpp:2724` dispatch the selected passes. | `SceneRenderPipeline.cpp` selects receivers and caster views. The graph owns the family manager, resources and immutable view records. GPUScene owns rows. The pass set keeps inputs alive and drains entries first. |
| Setup | `MeshDrawCommands.cpp:1422,1492-1508` moves the context and connects the finalization callback. | `DispatchInstanceSetup` takes the matching context once after upload. Ordering precedes inline work or the Execute continuation. Each pass waits for its own last task on destruction. Abandoned RDG work drains before graph storage retires. |
| Batching | `InstanceCullingContext.cpp:728-732` queues a batch with a destination or waits for immediate setup. | `RegisterPass` borrows a generated pass until its phase seals. `SceneRenderer.cpp` seals receivers before base and shadows before lighting. The manager joins only participating passes. RDG owns work, merged bins and range handles. Resources tasks finish packing before sizes, uploads and ranges resolve. |
| Consumption | `BasePassRendering.cpp:1636,1679` and `ShadowDepthRendering.cpp:1255` delegate through `MeshDrawCommands.cpp:1643-1659`. | `BuildRenderingCommands` validates graph identity and consumes the submission once. Direct streams wait locally. Sky faces, picking, water and translucency use their own pass outputs. No deferred callback holds the destination. |
| Recording and retirement | `MeshDrawCommands.cpp:1625,1754` submits through the context. The destructor at 1562 checks cleanup. | `Draw` reads the final mapping through recording. Compute publishes each participating view once across both bins. `FinishViews` waits for base and cascade recording before publishing totals. GBuffer feedback requires successful recording and dispatch. The pending query keeps its own expected arguments and readback. |

Durin keeps one registered view per receiver or cascade, direct CPU
streams and phase-local size decisions. These support independent sibling
recording, per-source picking and exact buffer limits. The manager has
no stereo or hierarchical visibility inputs. Runtime ownership is recorded
in [GPUScene](../../../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
and [frame preparation](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md#ownership-boundary).

#### Final verification

All paths below are under `Build/InstanceCulling56/`. Stage 5 and this
audit use identical runtime, test, shader and fixture inputs. Only the
plan changes after the tested revision.

- `baseline.csv` and `final.csv` match in order and in all columns across
  62 rows and ten scenarios, including route, merging, ranges, indirect
  policy, visibility, pass, cache work, submission counts and culling
  bytes. Both SHA-256 digests are
  `e598d042e1607d68a2db67f8a6a35b67bda246197d372de69d94a3cf17339e21`.
  The CSV records work. ID streams, ordering, reference pixels and
  graph intervals are checked separately by the native tests.
- `editor.xml` covers `GPUSceneVulkanTests` including the Stage 0 anchors,
  `RendererSceneContractTests`, `RendererSceneVulkanTests`,
  `RenderContractTests`, `ShadowGatherTests`,
  `DirectionalShadowBaselineVulkanTests`,
  `StaticMeshRenderPreparationVulkanTests`,
  `StaticMeshRenderPreparationQualificationTests`,
  `MaterialRenderingVulkanTests`, `SkyBoxTests`,
  `SkyBoxVulkanIntegrationTests`, `WaterSurfaceRenderingVulkanTests`,
  `WaterZoneVulkanTests`, `ViewportTests` including picking,
  `EditorGridVulkanTests`, `MeshPSOPrecacheVulkanTests` and
  `SandboxGameplayTests`.
- `dispatch.csv` has 36 samples in each of 12 combinations of workload,
  dispatch mode and profiling state. The replay verifies split, wrapped
  and native work. Admission adds a stack result and replaces per-pass
  capability queries with a family snapshot. The context allocation,
  kernel reuse, graph passes, binding ranges and upload path are retained.
  No CPU or GPU time comparison was made. Timing samples are diagnostic.
- `game.xml` passed `CookedWaterBodiesDemoVulkanTests` without skips
  on Win64 Release DurinGame. Build `SandboxGameReceipt` for Game and
  `DurinAssetTool`, `SandboxPluginBuild` and `Sandbox` for Release Editor.
  Refreshing the host and stale Water plugin inventory resolved the
  initial cook failures. The Editor cooked 16 packages into `Cook/`
  with roots `/Game/Levels/WaterBodiesDemo` and
  `/Engine/Materials/DefaultMaterial`. The replay used that absolute
  directory as `DURIN_WATER_DEMO_COOK_DIR`.

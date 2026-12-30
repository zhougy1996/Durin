# Metal RHI Parity Plan

Summary: Qualify Durin's shared rendering workloads on macOS Metal and Win64 Vulkan, migrate restrictive RHI contracts, and measure Metal memory and scheduling improvements.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

[Stage 1](#stage-1-evidence) is complete on Mac Metal. The
[optional feature audit](#optional-features-and-transfers) covers descriptor
fallback and transfer layouts. [Stage 2](#stage-2-evidence) passed on Mac
Metal, including [cooked graphics and lifetime checks](#typed-graphics-and-lifetime).
[Stage 3](#stage-3-evidence) covers direct and graph-owned attachments and
graphics state on Mac Metal. [Stage 4](#stage-4-evidence) passed the Mac
scene and presentation checks. [Stage 5](#stage-5-evidence) adds Metal
encoder labels, timing and submission observations and passed the Mac
qualification matrix. [Stage 6](#stage-6-evidence) has opt-in private heaps
and explicit placement on Mac Metal. [Shared ranges and earlier admission](#shared-heap-ranges-and-in-flight-retention)
reduce the [original overhead](#standalone-map-memory-comparison).
[Ordered pool reuse](#ordered-pool-reuse) removes the matched Water
control's steady 4 MiB penalty. Startup still incurs a temporary allocation.
Both modes remain disabled by default. Native Win64 Vulkan remains open. Remaining Stage 0
measurements and platform checks stay open. The [first baseline](#stage-0-evidence) covers C1,
the C2 shadow and Water descriptors, and C9 map dependencies and shared scene
checks. The [C3–C8 audit](#c3c8-baseline) covers current view, binding,
attachment, queue and allocation boundaries. The [Water captures](#water-rendering-baseline)
matched across Metal and MoltenVK in the Debug Editor baseline. The
[far-origin fix](#far-origin-water-detail) restores coverage and normal phase
in cooked Metal Game. [Release shader measurements](#metal-reassociation-cost)
support keeping the current policy pending a quiet full-frame comparison.
The [workload matrix](#workload-capability-matrix) records all six workloads.
[Graybox](#graybox-rendering-baseline) matched within one code on the Mac.
Its visibility query had no candidates. [Shadow ripples](../Investigations/GrayboxDirectionalShadowRipples.md)
remain open. The [M4 Release baseline](#release-graybox-baseline) sets
1080p offscreen time and memory limits using native command buffer times.
[Metal view timing](#metal-view-timing) now includes overlapping graphics work.
The [cooked Water baseline](#release-cooked-water-baseline) passed memory
and median limits. GPU p95 exceeded 2 ms in the first check and passed
on repeat. [GPU performance states](#cooked-water-gpu-performance-states)
explain the reproduced swings. Keep 30 warm-up frames and leave the
2 ms gate open.
[Standalone Water](#standalone-water-presentation) passed the M4
2560×1440 source Game presentation and GPU checks with cooked content.
[Standalone Metal allocations](#standalone-water-memory) stayed within
360 MiB including startup and 328 MiB during play. Exact physical GPU
residency, native Win64 Vulkan and staged Game
delivery remain open. The [Mac feature checks](#mac-feature-checks-and-water-repeat)
passed their semantic oracles. Desktop activity limits timing to diagnostics.
The Water repeat still straddled the original 2 ms p95 limit.

Historical source baseline `5e6558a69`, Apple M4, macOS arm64 Debug Editor.
At that revision the Water change was exercised on the working tree with the
same relevant inputs. Sandbox opened WaterBodiesDemo for 120 ticks and the
default map for three. Water world queries, sampled R32 float target creation
and transfer tests passed. Debug Game built Water and MetalRHI. Earlier fixes
covered cube face units (`5474e7197`) and cascade PSO reuse (`c4b781519`).
These runs establish useful reproducers. They do not prove matching water
pixels, cooked Game behavior, a complete Metal suite or a performance gap.

## Goal

A renderer feature selects a path from portable capabilities and receives the
same observable result on each qualifying backend. An unsupported combination
is predictable before graph construction. A failed required allocation remains
a failure. The reference workloads are Sandbox GrayboxStage15, WaterBodiesDemo,
sky lighting, GPU culling, editor picking and a cooked scene. Qualify native
Apple Silicon Metal and native Win64 Vulkan independently. Use
`SceneRenderQualificationTests` for scene rendering, `SkyBoxIntegrationTests`
for sky materials, and `GrayboxSceneQualificationTests` for the visible effect
of sky lighting on each platform. [macOS Vulkan retirement](MacOSVulkanRetirement.md#stage-4-evidence)
supersedes same-host comparisons and the MoltenVK retirement follow-up.
Earlier measurements remain historical evidence.

Require resource, graphics, shader, submission and diagnostic coverage below.
Keep native wide lines, separate compute queues and split barriers conditional
on a demonstrated use and backend support. Bindless, ray tracing, mobile Apple
platforms and new renderer features are outside this plan. Preserve the
single-command indirect draw and dispatch contract on both backends.

## Architecture and local UE reference

Reviewed the local `UnrealEngine-5.8.4-release` tree under
`Engine/Source/Runtime/Apple/MetalRHI/Private/`. The locations below refer to
that revision. Use the mechanisms as design evidence and implement them through
Durin's existing abstractions.

| Local UE source | Observation and Durin decision |
| --- | --- |
| `MetalRHI.cpp:812–827,982–986,1463`, `MetalDevice.h` | UE selects depth formats, separates R32 float mapping from filtering and probes sample counts. Build an immutable device profile. A native format mapping alone grants no usage. |
| `MetalUAV.cpp:212–215,304–337,425–444` | UE checks native linear texture alignment and converts logical cube ranges to faces. Durin already expands in RHI view resolution. Consume those faces directly, including the first slice. |
| `MetalPipeline.cpp:123–178,727–764`, `MetalStateCache.cpp:627–638` | UE derives pipeline attachment identity and configures physical MSAA and resolve attachments separately. Derive identity from Durin's canonical key. Preserve per-pass load, store, resolve and clear behavior. |
| `MetalCommandEncoder.cpp:959–972,1127–1135`, `MetalCounterSampler.cpp:242–274` | Restore labels across encoder changes, apply fill and depth clip state at encoding, and sample counters only on supported boundaries. |
| `MetalBuffer.cpp:1467–1501`, `MetalTexture.cpp:275–287` | UE uses device-gated heaps and relinquishes eligible private textures. Pooling, explicit overlapping allocations and GPU lifetime handoff are separate decisions. |
| `MetalDevice.h:21–25`, `MetalRHI.cpp:1773–1777`, `MetalSubmission.cpp` | This UE revision enumerates only Direct. Payload batching and parallel CPU recording are useful with one GPU queue. No evidence here requires a second queue. |

**Ownership.** Renderer selects feature policy. RenderCore and RDG own pass
requirements, physical lifetimes and scheduling. RHI owns structural validity,
portable queries, canonical keys, transitions and failure semantics.
ShaderFormat and ShaderBuild own reflected binding intent and cooked identities.
MetalRHI owns device facts, native descriptors, encoders, allocation and
completion. VulkanRHI provides an independent implementation. Neither backend
depends on the other. Renderer must never inspect native handles or branch on
the Metal name to repair a missing capability.

Build one backend-private device profile at initialization. Use it to derive
the portable snapshot and to resolve a normalized descriptor into a native
creation description or a precise unsupported reason without allocating.
Creation consumes the same resolution logic. Check view, sampler, attachment
and shader requirements at their own boundaries. Avoid a second format table
in validation, a parallel PSO cache or a second RDG scheduler.

## Contract blockers and migration decisions

This register separates historical policy from hardware constraints. Paths in
the table are relative to `Engine/Source/Runtime/`. An entry is closed only
when its stage records the old invariant, replacement, callers, negative test
and owning document. Recheck against the execution revision.

| ID and owner | Current constraint and impact | Required disposition |
| --- | --- | --- |
| C1 RHI creation | [Capabilities](../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#texture-validity-and-support) previously described null on unsupported creation. Both backends terminate and [creation Stage 5](Archive/2026-12/RHICreationContractTightening.md#stage-5-align-ue-creation-semantics) requires ordinary allocations to succeed. Late discovery crashed Water. | S0 corrected the contract. S1 audit feature admission. Query optional paths before allocation. Distinguish descriptor errors, required allocation failure, alias eligibility before creation and accepted PSO compilation failure. |
| C2 Device limits | At Stage 0 the snapshot advertised 8192 for 2D and six layers despite broader exact admission. [Stage 1](#stage-1-evidence) aligns the limits. A dimension bit cannot specify filterability, blending or shader writes. | S1 define guaranteed limits versus exact combinations. Replace unrelated constants with device facts or justified conservative bounds. Keep ES3_1 independent of optional features. |
| C3 Views and volumes | [Stage 2](#stage-2-evidence) admits single-mip layered color writes and resolves cube faces as physical array layers. Metal supports RGBA8_UNORM and RGBA16_FLOAT sampled and storage arrays and volumes. | Keep attachment and volume usage restrictions separate from shader view support. |
| C4 Typed buffers | [Resource views](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md) share logical validation. Metal binds native texture buffers and Vulkan checks texel-buffer features. | See [typed graphics and lifetime](#typed-graphics-and-lifetime) for Metal replay and MoltenVK renaming. |
| C5 Depth and samples | [Stage 3](#stage-3-evidence) admits D32S8, device-qualified 2×/4× attachments, color resolve, line fill and depth clamp. | Preserve exact D24S8 identity. Query the full descriptor. Depth resolve and non-unit line width remain unsupported. |
| C6 PSO identity | RHI compares active targets, resolve presence, depth access and raster samples. | Keep load/store actions and clear values in the pass. Both backend checks and Metal binding use the same comparison. |
| C7 Execution | [Compute](../Runtime/Rendering/RHI/SynchronousComputePipelines.md) requires an independent queue for physical AsyncCompute. Metal maps roles to queue zero. Vulkan synchronization2 is API-specific. | S5 preserve logical-to-physical mapping and explicit memory dependencies. S7 gate independent scheduling on actual queues. Never report Vulkan features to enable portable code. |
| C8 Memory | [Experimental aliasing](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md#experimental-transient-aliasing) assumes distinct resources sharing a retained backing. Metal uses shared buffers and private textures. RDG must choose independent storage before calling a required-success alias factory. Early release can invalidate recorded users. | S6 separate CPU-visible storage and private heaps. Require a compatible placement and lifetime proof or revise the experimental interface with both backends before enabling aliasing. |
| C9 Qualification | Win32-specific Water tests and backend-named fixtures couple workloads to Vulkan setup. Plugin eligibility and successful launch alone cannot establish visual correctness. | S0/S4 extract shared inputs and oracles, keep platform setup local and check actual map, pass execution and readbacks. Preserve the original Vulkan gates. |

Follow [public API stability](../Runtime/Rendering/RHI/RHIPublicAPIStability.md).
For a shared change, search all source and test roots in `Durin.dworkspace`,
including Engine plugins and Sandbox. Migrate validation decorators, test
devices, both backends, reflected data and consumers in the same change.
Version affected shader and Cook keys. Retire the superseded rule and update
the owning contract. Do not preserve obsolete behavior behind a second API.

If a contract blocks progress, report its ID or add a row immediately with
source evidence, affected workload, proposed migration, compatibility risk,
decision owner and blocked gate. Record the decision before changing direction.
Continue independent stages. Never convert a blocked test to a passing skip.

## Coordination with active plans

This plan owns Metal capability expansion and observable cross-backend results.
Reuse the owning plan's implementation and exact receipts where inputs match.
Do not close another plan from a subset of its tests.

- [RHI Resource Views](Archive/2026-12/RHIResourceViews.md) owns view hierarchy and backing
  migration. Metal Stages 2 and 5 passed. Preserve the qualified backing
  lifetime when extending C3/C4.
- [RHI Creation Contract Tightening](Archive/2026-12/RHICreationContractTightening.md) closed
  with the Metal allocation fault-injection waiver. Retain its failure
  classification. The waiver supplies no native OOM evidence.
- [Native Test RHI Consolidation](Archive/2026-12/NativeTestRHIConsolidation.md) and
  [RHI Validation Architecture](RHIValidationArchitecture.md) own decorator
  coverage and ordered replay. Validation Stage 8 passed its Mac RHI matrix
  and awaits a Win64 queue rerun.
  Preserve the existing fixtures. [RHI Transition Architecture](Archive/2026-12/RHITransitionArchitecture.md)
  owns handoffs and cancellation. Respect its ordering with validation work.
- [Metal Cooked Libraries and Load Preparation](MetalCookedLibrariesAndLoadPreparation.md)
  owns metallib production, retention and preparation. Extend its existing
  identities and compare first-draw counters when changing shader inputs.

## Implementation Stages

### Stage 0: Freeze workloads and resolve contract conflicts

Track changes from the recorded revision. Outcome is a reviewed support matrix and a
reproducible failure inventory before changing shared behavior.

- [x] Reconcile C1 against both backend implementations and negative test sources.
- [x] Check C2 sampled Water depth and shadow atlas admission on M4.
- [x] Run the three Mac baseline targets and verify C9 map resolution with
  and without Water content. Keep native Windows and rendered Water separate.
- [x] Trace C3–C8 through shared contracts, consumers, backend admission and
  tests. Record current Metal restrictions separately from hardware limits.
- [x] Extract the shared Water tests, compare Mac Editor readbacks and record
  the first failing cooked Game check without relaxing the original oracle.
- [x] Reproduce and fix the cooked Metal far-origin deviation. Check coverage
  and decoded normals over the full frame at two whole-period translations.
- [x] Measure the effect of disabling Metal reassociation on non-Water
  workloads and review whether to narrow the policy.
- [x] Complete the [C1–C9 matrix](#workload-capability-matrix) for each workload.
  Define formats, usages, shader inputs and first failing operation. Classify each cell as required,
  device-dependent with fallback, explicitly unsupported, or unverified.
  Name the evidence for each.
- [x] Correct [Metal view timing](#metal-view-timing) and compare both replay modes against native GPU spans.
- [x] Set and independently recheck [Release Graybox budgets](#release-graybox-baseline)
  for render CPU, native GPU, serialized elapsed time and memory on M4.
- [x] Establish [Release cooked Water budgets](#release-cooked-water-baseline)
  on M4 with independent checks and unchanged image oracles.
- [x] Trace [cooked Water GPU performance states](#cooked-water-gpu-performance-states)
  and compare fixed warm-up lengths with equal sample counts.
- [x] Measure [standalone Water presentation](#standalone-water-presentation)
  and check the M4 sustained view and presentation budgets independently.
- [x] Establish [standalone Water memory](#standalone-water-memory)
  budgets for in-flight allocations and process peaks on M4.
- [x] Record [Mac feature checks and Water repeat](#mac-feature-checks-and-water-repeat)
  with matching output oracles and separate timing qualification status.
- [ ] Demonstrate repeatable cooked Water GPU p95 at the original 2 ms
  limit before accepting the timing gate.
- [ ] Pin device, OS, SDK, driver, shader profile, backend, validation mode,
  replay mode, asset revision, camera, resolution, time and image tolerances.
  Set budgets for the remaining workloads from repeated runs before tuning.
  Record the rationale for any device-dependent exclusion.
- [ ] Establish the baseline using MetalRHIHeadlessTests, MetalBindingPlanTests,
  MetalSceneQualificationTests and matching native Win64 Vulkan cases. Record
  failures separately from unavailable hardware and check actual map and plugin
  selection in the rendered workloads.
- [ ] Exit when each required cell has an owner, a reproducer, a comparison
  oracle and an acceptance threshold. Carry unresolved platform access as a
  visible gate. Freeze independent rows even if another owner is blocked.

#### Workload capability matrix

This inventory classifies the six [reference workloads](#goal) on M4 Metal.
Water Editor uses the shared surface and zone fixtures and the same
WaterBodiesDemo map as Cooked Game. Picking covers the renderer hit map. The Editor
selection service remains open. See the separate [source Game check](#standalone-water-presentation).

- **R** requires the named path and its row's oracle. **F** allows a
  device-dependent optimization only with the stated fallback.
- **X** records an explicit implementation rejection of the named variant.
  A workload can render without using that variant. **U** means the stated
  operation lacks evidence. No native Win64 result is inferred from a Mac
  run. All native Win64 cells await independent qualification.
- Use the row links and boundary notes for reproducers and first failures.
  Shared policy evidence applies at the indicated boundary. A successful
  draw alone does not establish that an optional path ran.

| Contract and owner | Graybox | Water Editor | Sky lighting | GPU culling | Picking | Cooked Game |
| --- | --- | --- | --- | --- | --- | --- |
| [C1 creation](#stage-0-evidence) · RHI | R atlas | R depth snapshot | R cube | R draw buffers | R ID and depth | R wet targets |
| [C2 limits](#stage-0-evidence) · MetalRHI | R sampled D32 | R sampled R32_FLOAT | R 128² cube | R 64 instances per group | R 640×360 | R 257² capture |
| [C3 views](#c3c8-baseline) · RHI and Renderer | R depth SRV and volume sampling | R 2D SRVs | R cube SRV and face UAV | R structured views | R 2D attachments | R depth and detail SRVs |
| [C4 formatted SRV/UAV](#c3c8-baseline) · ShaderBuild and MetalRHI | X | X | X | X | X | X |
| [C5 graphics](#c3c8-baseline) · MetalRHI | R D32 cascades | R color and depth | R face targets | R GBuffer and depth | R RG32_UINT and D32 | R wet color and depth |
| [C6 PSO compatibility](#c3c8-baseline) · RHI | R cascade reuse | R snapshot outputs | R face rendering | R direct and indirect | R integer output | R cooked layouts |
| [C7 queues](#c3c8-baseline) · RenderCore | F serial cloud work | F serial | F serial filtering | F serial visibility | R graphics and copy | F serial |
| [C8 allocation](#c3c8-baseline) · Renderer and RHI | F independent | F independent | F independent | F independent | R separate targets | F independent |
| [C9 observations](#graybox-rendering-baseline) · Renderer, World and Water | R pixels, fallback and transient instance counts | R map, surface and zone | R energy and SH9 | R counts and bytes | R IDs, U Editor selection | R wet and far probes and source Game launch |

**Resource and failure boundaries.** For C1–C3 the Renderer must reject
unsupported optional descriptors before RDG allocation. Ordinary creation
is terminal on failure. Use the exact query and negative tests in
[Stage 0 evidence](#stage-0-evidence). For C5–C6 all required targets here
are single-sample. Metal rejects multiple-mip D32 and D24S8. See
[Stage 3](#stage-3-evidence) for D32S8 and multisample support. [Stage 2](#stage-2-evidence) extends the
original single-layer storage contract. A PSO mismatch on format, depth access, resolve or
sample count must fail compatibility. Clear versus Load must remain legal.
The [C3–C8 tests](#c3c8-baseline) also isolate these boundaries independently
of map content.

- **Graybox and picking.** The shadow receiver samples a D32 atlas through
  `Texture2D<float>` and a comparison sampler. Clouds consume sampled 3D
  density. Hit proxies write an ID and distance bits to RG32_UINT against
  D32. Check the [captured IDs and feature controls](#graybox-rendering-baseline).
  The ID comparison covers only the first word. The independent authored
  scissor test checks both words.
- **Water and cooked data.** The [Water captures](#water-rendering-baseline)
  require the snapshot SRVs listed under C2, including explicit loads of
  R32_FLOAT. Missing Water content first breaks dependency resolution.
  The historical Metal allocation failure was at the depth snapshot. With
  that fixed, the first cooked numerical failure was detail phase after
  translation. Retain the [full-frame coverage and normal oracle](#far-origin-water-detail).
- **Sky and visibility.** `SkyLighting.slang` reads `TextureCube<float4>` and
  writes `RWTexture2D<float4>` on RGBA16_FLOAT faces. Use the C3 energy and
  SH9 limits. `InstanceCulling.slang` reads structured items, batches, views
  and scene rows, then writes structured visible IDs and raw indirect
  arguments. Require exact attachments and counts in the grouped fixture.
  No workload requires a formatted buffer. C4 fails first when ShaderBuild checks
  reflected texel roles before MSL translation, independently of these structured and raw
  bindings. The direct view guard is a separate negative test.
- **Execution and storage.** C7 falls back at queue selection because both
  Metal roles map to queue zero. C8 falls back before alias creation because
  the allocator lacks backend support. Require serial completion in order,
  zero physical alias barriers and unchanged pixels in the respective
  [queue, allocator and scene tests](#c3c8-baseline). Independent overlap
  and heap savings remain unverified across workloads.

#### Graybox rendering baseline

On 2026-12-26 the temporary `FMetalGrayboxQualificationTests.AuthoredArena`
probe used the runtime and assets of `6ea17764b` with the M4 Debug Editor
environment in [Stage 0 evidence](#stage-0-evidence). The local harness and
receipts remain under `Build/Graybox/` (`temporary.cpp`, `*-details.log`,
XML, raw frames and PNG previews). The temporary target was removed after capture. Recreate it by mounting Engine and Sandbox content, loading
`/Game/Levels/GrayboxStage15.GrayboxStage15` (map blob `cd7e4d274`),
waiting for compiled assets and published sky lighting, then rendering an
offscreen view family after warmup. Use zero tick delta, no temporal view
state, eye (−12, −7, 31), aim (0, 0, 1.5), 60° perspective, near/far
0.1/500000, 640×360 SRGBA8_UNORM with CPU readback, default FXAA and EV 0.

Metal threaded with validation on and inline with validation off matched
byte for byte across captures. Threaded MoltenVK with validation on
(API 1.3.334, driver 0x28a1) differed on five lit pixels by at most one
code per channel. Use exact replay and ID equality, and at most one code
per channel for this same-host lit comparison only. Count a changed RGB
pixel below when any channel changes by more than two codes.

| Control | Required observation and M4 result |
| --- | --- |
| Directional shadows | Three cascade passes and a visible floor shadow. Disabling shadows changed 10,374 floor pixels. Track [floor ripples](../Investigations/GrayboxDirectionalShadowRipples.md) separately. |
| StudioSkyLight | Zero intensity changed all 31,167 floor pixels. Center RGB fell from (89, 100, 122) to (55, 55, 55). Background at (10, 10) stayed (144, 170, 202). |
| Post processing | `Scene.PostProcess` ran. Disabling FXAA changed 4,418 pixels. EV +1 brightened the center to (137, 149, 171). |
| Picking | Assign IDs 1–5 to floor, east, north, south and west. Require identical maps, a floor center and zero background at (10, 10). Counts were 31,167, 4,431, 4,172, 2,188 and 1,946 respectively, plus 186,496 background pixels. |
| Culling | Repeat, GPU culling disabled and indirect draws disabled each reproduced the lit bytes exactly. The enabled view had one local direct submission and zero indirect submissions. The statistics observer (`MeshDrawCommandStats.h` at the time of measurement) cancels an empty candidate readback. No Graybox visibility count was measured. |

For actual GPU work, `GPUCullingPreservesAttachmentsCountsAndFallback`
passed all four Metal/MoltenVK and inline/threaded combinations with validation
on and off (`Build/Graybox/counts{,-off}.xml`). Each 64-instance group
retained exact visible and culled counts, including 0, 32 and 64 visible.
The [Stage 4 instance probe](#stage-4-evidence) adds an eligible range to
the loaded scene and keeps the authored control unchanged.

#### Stage 0 evidence

2026-12-26, source and checked-in assets at `70b8bd4f2` plus the two test
changes here. Apple M4 (10 GPU cores), macOS 27.0.1 build 26A434 with its
system Metal driver, SDK 26.5, `MacOS-arm64-Debug-DurinEditor`, existing
caches. Editor targets use SPIR-V 1.5 with MSL 2.0 source on Metal and
SPIR-V 1.5 on Vulkan. GPU runs used the host session outside the sandbox.

| Owner and classification | Reproducer and acceptance | Observed result and first limitation |
| --- | --- | --- |
| C1 RHI, required | `RecordedBufferTextureRoundTripCompletesOnGPU` adds resolve usage to the transfer texture. Require false from the query and terminal failure on forced ordinary creation. | Passed on Metal. The Vulkan counterpart `CapabilitiesAndExactTextureSupportRejectBeforeNativeCreation` uses a cube array. Source checked, native rerun pending. |
| C2 Renderer and MetalRHI, required | `R32FloatSupportsSampledColorTargets` creates a 16×16 R32_FLOAT color target and SRV. `RequiredColorFormatsPreserveTransferBytes` requires exact bytes. | Passed. The historical Water failure was unsupported creation of `Water.BackgroundDeviceZ`. No filtering or full Water draw claim. |
| C2 Renderer and MetalRHI, required single mip, unsupported multiple mips | `ShadowAtlasSupportCoversPublishedResolution` queries sampled D32 depth at the published 2D limit. Require true for one mip and false for two structurally valid mips. | Passed without allocating a maximum-size atlas. `DepthArrayLayersDrawIndependently` separately exercises real array layers. |
| C9 World and Water, required | `WaterBodiesDemoRequiresWaterContentMount` resolves the exact Sandbox map in both fixtures. Check the soft WaterZoneSurface reference separately from hard dependencies. | Mounted content resolves both. Removing only the Water mount leaves the map visible, removes the material and reports a missing dependency under `/Plugins/Water/`. |
| C9 Renderer, required | `GPUCullingPreservesAttachmentsCountsAndFallback` compares direct and indirect color and attachment bytes with zero differences and exact visible and culled counts per 64-instance group. | Passed independently on Metal and MoltenVK, inline and threaded. No cross-device image tolerance inferred. |
| C9 Water, required | Renderer owns shared surface and zone probes. Water owns cooked detail phase. Platform runners select device and shader data. | Mac Editor and cooked Metal pass. See [Water captures](#water-rendering-baseline) and the [far-origin fix](#far-origin-water-detail). Native Windows remains unverified. |

**C1 and C2 trace.** `DynamicRHI.h` declares the query and required creation.
`ValidateTextureCreateDesc` owns structure. `RHIValidationContext.cpp` forwards
both calls and initializes transient state on creation. `VulkanTexture.cpp`
checks normalized image properties. `MetalDynamicRHI.cpp` queries the same
predicate before allocation. Both terminate on unsupported creation.
`RendererRDGAllocator.cpp` calls ordinary creation on a pool miss, so optional
feature selection belongs before RDG allocation. No production change was
needed for the [creation rule](../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#texture-validity-and-support).

At Stage 0 Metal published 2D 8192, cube 16384, six layers and one sample.
Its predicate allowed up to 16384 for 2D, 2048 per volume axis and 2048 2D array
layers for selected usages. See the [revised limits](#stage-1-evidence).
`DirectionalShadowRenderer.cpp` sizes the atlas from the snapshot.
`SingleLayerWaterRendering.cpp` requests single-mip sampled color targets
for RGBA16_FLOAT background, normal/roughness and F0, R8_UNORM coverage and
R32_FLOAT device depth. `WaterSnapshotFragmentMain` writes depth to target 1.
`SampleWaterBackground` uses explicit texel loads. Stage 1 separates
that requirement from hardware filtering.

**C9 fixtures.** The synthetic scene in `SceneRenderQualification.h` starts
at 96×64 SRGBA8_UNORM, eye (0, 0, 2500), forward normalized (1, 0, 0.1),
60° perspective. Preserve its resize, world shift and fallback cases.
The cooked Water reference uses 257×257, zero origins, half-width 257/9,
0.75 s, forced LOD0 and automatic LOD. Require one nearest-depth and one
shading pass when wet, zero shading passes after zone removal, changed wet
versus dry probe colors and the existing normal thresholds at 0.25 and 1.5 s.
Cross-device image tolerances and optimized budgets outside
[Graybox](#release-graybox-baseline) and [cooked Water](#release-cooked-water-baseline) remain open.

**Receipts.** `Build/ParityS0-{on,off}.xml` passed MetalRHIHeadlessTests,
MetalBindingPlanTests and MetalSceneQualificationTests with corresponding
`DURIN_RHI_VALIDATION` values. After adding the atlas case the complete
headless target passed again in `Build/ParityS0-headless-{on,off}.xml`.
Binding and scene inputs were unchanged. `Build/ParityS0-{isolated,world}.xml`
passed both Water world cases and `TravelBetweenCheckedInSingleLevelWorldMaps`
(including GrayboxStage15) separately and together. An initial failing fixture
also hit a shutdown exception in `FGlobalTaskQueue::FHazardSlot` destruction.
It did not recur in the corrected runs. Its cause remains unconfirmed.

#### Water rendering baseline

2026-12-26, `15bb8972d` plus the fixture changes here, same M4, SDK and
checked-in Sandbox assets. No runtime or shader changes. The Windows targets
retain their Vulkan test names. Set `DURIN_TEST_KEEP_WORK=1` to retain raw
frames under each reported test work directory. RDG copies are queued during
the pass and consumed after the frame. Final SRGBA8 targets allow CPU readback.

**Editor.** Run `./DevTool test WaterSurfaceRenderingMacTests WaterZoneMacTests`
with `DURIN_RHI_EXECUTION=threaded`, `DURIN_RHI_VALIDATION=on` and separately
`DURIN_RHI_BACKEND=metal` and `vulkan`. Both passed. The Metal run also passed
`MetalSceneQualificationTests`. Reports are `Build/WaterS0-{editor,vulkan}.xml`.
MoltenVK reported Vulkan 1.3.334, driver 0x28a1. Compare the following files
byte for byte between runs. Equality here describes this host only.

| Editor capture | Comparison and independent oracle |
| --- | --- |
| `WaterSurfaceFrames/bed.rgba16f`, 320×240 | Identical. Linear RGB at x=160, y=195/120/45 matches exp(−2d) for d=0.25/1/2 m within max(0.002, 1% of expected). |
| `WaterZoneFrames/fine.r32f`, 129×129 | Identical. At 0.75 s the fixed and automatic LOD checks retain the 1 mm world-height bound and river priority. |
| `WaterZoneFrames/near.rgba16f`, 129×129 | Identical. Compare the normal/roughness attachment at view height 5, half-width 1.5, forced LOD0. Motion, distance fade and seam checks remain active. |

**Cooked Game.** Refresh `DurinAssetTool` and `SandboxPluginBuild` in Editor,
then `SandboxGameReceipt` with `--preset MacOS-arm64-Debug-DurinGame`.
`./DevTool cook --target macos --configuration Debug --root /Game/Levels/WaterBodiesDemo --output-dir Build/ParityWaterCook`
produced 16 packages, zero hits. `RuntimeCook.json` SHA-256 was
`b3978350e9fa698ddf6eb433bfbfea3fa8c363a249e616b75dba3e65cb21078b`.
Set `DURIN_WATER_DEMO_COOK_DIR` to that absolute output directory and run
`./DevTool test CookedWaterBodiesDemoMetalTests --preset MacOS-arm64-Debug-DurinGame`.
`Build/WaterS0-{game,game-inline}.xml` cover threaded/validation on and
inline/validation off respectively. Both failed only the original check below.

- The Game fixture loaded `/Game/Levels/WaterBodiesDemo.WaterBodiesDemo`,
  the plugin material and its bound detail texture with cooked shader data.
  Snapshot, nearest depth and shading each ran once. Shading read
  `Water.BackgroundDeviceZ` as `WaterBackgroundDepth`. At 0.75 and 2.5 s,
  forced LOD0 wet RGB differed from dry RGB at ocean (12, 0), lake (−18, 12),
  upstream (−14, −10.6) and mouth (1.5, −9). Both river queries retained
  priority. Removing the zone removed nearest depth and shading.
- `WaterDemoFrames` contains 257×257 RGBA16F `wet-075`, `wet-250`, `dry`,
  `near-normal` and `far-normal` files. Each matched across execution modes.
  Explicit FileIO teardown removed the earlier exit-time hazard-slot exception.
- **Original failure.** At 0.25 s with waves removed, keep view offset
  (2.375, −3.125, 0) and translate the water actors and scene by
  (1207959552, −1207959552, 0). All 25 samples in each 5×5 patch exceeded
  the original decoded normal distance limit of 0.001. Ocean peaked at
  0.029113 and lake at 0.016660.

#### Far-origin Water detail

2026-12-26, source `76a9e204f` plus this fix, unchanged M4 and Sandbox assets,
Apple Metal 32023.883. `Build/WaterFar-before.xml` reproduced the original
failure. The view and primitive uploads both retain the float residual of a
double-precision translation. Three operations determine the rendered result.

- `WorldUV` wraps the high origin first. Metal's default fast `fmod` lost
  the phase at 1207959552 m. Selecting `metal::precise::fmod` alone restored
  the 50 interior normals but left 4247 differing coverage pixels.
- Metal could reassociate `(primitiveHigh − viewHigh) + (primitiveLow − viewLow)`
  into separate primitive and view sums, losing local offsets. Preserving
  subtraction order restored coverage. The original frame then matched exactly.
- Adding 144 m preserves both the 4.5 m and 16 m periods but crosses a
  128 m float step. The low origin now spans several tiles. Before wrapping
  the combined uniform phase, 698 pixels differed and one decoded distance
  reached 0.001462. Reduce the phase again before adding pixel position.
  Pixel coordinates stay continuous for implicit texture gradients.

ShaderBuild applies precise remainder and disables reassociation in translated
MSL for both source and library delivery. Other fast math remains enabled.
The Metal translation revision invalidates prior shader products. Recook
existing output. See [Metal reassociation cost](#metal-reassociation-cost).

**Verification.** Repeat the baseline cook with `Build/WaterFarFinalCook`
and point `DURIN_WATER_DEMO_COOK_DIR` at that output. The fresh cook built
16 packages with no hits. `Build/WaterFar-{game,inline}.xml` cover threaded
validation on and inline validation off. Each checks the 257×257 coverage
mask exactly and requires decoded normal distance below 0.001 at every pixel
for both translations. `near-normal`, `far-normal` and `split-normal` were
byte-identical in both modes. See [standalone presentation](#standalone-water-presentation).

`Build/WaterFar-regression.xml` passed both Metal Water targets, material
cook, Metal scene, shader qualification and Metal shader cook. Its one failure
was a rejected cached library reported as a generic miss. After retaining
the validator diagnostic for cache-only requests, `Build/WaterFar-cache.xml`
passed RenderShaderBuilderTests, DerivedDataBuildTests, ShaderBuildQualificationTests
and MetalShaderCookIntegrationTests. `Build/WaterFar-vulkan.xml` passed both
MoltenVK Water targets.

#### Metal view timing

On M4, the original Release Graybox comparison at `0185a2a27` reported
20.225 ms median RHI time against 2.333 ms native and 2.912 ms elapsed.
All 120 queries exceeded their enclosing CPU intervals. Two independent
errors contributed.

- Native blits separated by 0, 10 and 20 ms showed that resolved timestamp
  differences already matched native GPU seconds converted to nanoseconds.
  The CPU Mach conversion multiplied those differences by another 41⅔.
- Removing the conversion alone yielded 0.488 ms median against a native
  2.301 ms. The trailing blit could run before earlier graphics finished.
  [Metal timing](../Runtime/Rendering/RHI/RHIDiagnosticsAndConformance.md#gpu-timing)
  now includes fully enclosed buffers while preserving partial boundaries.

At `765f1b129` plus the fix and temporary observer, repeat the [Release
Graybox setup](#release-graybox-baseline) with the view timing sink on.
Each frame had 15 buffers. All 120 threaded and 120 inline queries agreed
with the native span within 1 ns, including rounding. These are accuracy
checks with different instrumentation from the original 13-buffer budget.
See `Build/WaterRelease/{probe-full.log,check.csv,span.csv,span-inline.csv}`.
The permanent `ResolvedMarkersAndEnclosedBuffersUseHostNanoseconds` case
compares a single encoder with native time and delivers a late buffer after
the marker. Keep the existing nested reuse and shutdown case in both modes.

#### Release cooked Water baseline

2026-12-27, `765f1b129` plus the Metal timing fix. Use the same M4, OS,
SDK, driver, compiler and quiet desktop protocol as [Graybox](#release-graybox-baseline).
Both Release presets used `-O3` and Tracy off. Build DurinAssetTool, Sandbox
and SandboxPluginBuild in Release Editor and SandboxGameReceipt in Release
Game from matching source. Select the Release Editor Cook host explicitly,
target macOS Release and cook `/Game/Levels/WaterBodiesDemo` without
incremental reuse. The validated generation in `Build/WaterRelease/Cook`
contained 16 packages, zero hits. RuntimeCook.json SHA-256 was
`2a078f0d8e05cc3b1c0583154a0df209c8214e0645b7c27ad4be373f87aacb8d`.

Use `MacOS-arm64-Release-DurinGame`, `CookedWaterBodiesDemoMetalTests`,
threaded Metal, validation off, one test job and prepared Metal shaders.
The temporary test-only `instrument.patch` adds `DURIN_WATER_FRAME_BASELINE=1`
to the existing fixture. Preserve its independent CPU-only timing mode.
Set `DURIN_WATER_DEMO_COOK_DIR` to the absolute Cook directory. Render the
same 257×257 SRGBA8 target at 0.75 s, forced LOD0, zero origins, orthographic
half-width 257/9, frustum culling disabled. This measures the fixed semantic
probe, not a 1080p viewport. Exclude loading, graph capture and pixel copies
from timing. Drain after each frame. The GPU column uses the corrected
whole-view RHI query with both markers. Keep this instrumentation fixed
because it changes dispatch relative to the Graybox measurement.

Each of nine fresh processes warmed 30 frames and measured 120. The first
three set limits using the [Graybox rounding and headroom rules](#release-graybox-baseline).
Use 1 MiB rounding for the smaller Metal and RDG allocations, 8 MiB for
process memory. Times below are the median of three run medians and the
median of three nearest-rank p95s, in ms. Memory rows are maxima in MiB.

| Metric | Calibration 1–3 | Limit | Check 4–6 | Repeat 7–9 |
| --- | ---: | ---: | ---: | ---: |
| Render CPU | 0.127 / 0.138 | 0.15 / 0.18 | 0.129 / 0.159 | 0.126 / 0.137 |
| GPU view | 1.543 / 1.660 | 1.8 / 2.0 | 1.557 / **2.054** | 1.544 / 1.581 |
| Elapsed through drain | 2.070 / 2.231 | 2.3 / 2.8 | 2.092 / 2.700 | 2.066 / 2.280 |
| Metal allocated at frame end | 10.250 | 11 | 10.250 | 10.375 |
| RDG peak active, logical | 2.583 | 3 | 2.583 | 2.583 |
| RDG retained, logical | 3.701 | 4 | 3.701 | 3.701 |
| Process physical footprint | 191.94 | 208 | 192.05 | 191.56 |
| Process resident set | 64.30 | 72 | 64.22 | 64.14 |

**Decision.** Retain the limits. The first GPU p95 check failed and the
repeat passed. Keep tail acceptance open. Runs 5 and 6 had 10 and 20
samples above 2 ms respectively, all within the first 30 measured frames.
Keep those samples and the original warm-up. All 1,080 GPU intervals
were positive and within elapsed time. Each process held Metal allocation
constant over sampling.
RDG reported 17 cumulative misses and no evictions. Frame-end allocation
cannot establish peak physical residency.

**Evidence.** All nine runs passed the [cooked scene oracles](#water-rendering-baseline).
Each of six readback files matched across processes. Near, far and split
normal captures also matched one another. Under `Build/WaterRelease/` retain
`run.zsh`, `instrument.patch`, `collect.py`, `budget.py`, `verify-tail.py`,
`r1`–`r9` CSV, XML, hashes and full logs, `cal.txt`, `verify.txt`, `tailcheck.txt`
and both result tables. With temporary code removed, Release Game passed
inline validation off and threaded validation on. Release Editor validation
on passed 51 Metal headless and 16 scene tests. Both timing cases passed
again with validation off. See `game-inline.xml`, `game-on.xml`,
`editor-on.xml` and `editor-off.xml`.

#### Cooked Water GPU performance states

2026-12-27, `befd88d56`. Reused the Release Cook, view and per-frame
drain above. In two diagnostic processes (d1, d2), recorded seven blocks
of 240 frames each. After the initial block, repeated three pairs of
a 1.5 s pause, a block and an immediate second block. Sampled system GPU
state residency via IOReport with 4 ms and 20 ms sleeps respectively.
Only associated a frame with a state when the entire draw through drain
fell between reads and one active state accounted for at least 80% of
the residency delta including idle. All frames count toward timing.

| Dominant state | Matched frames | Median GPU ms | Above 2 ms |
| --- | ---: | ---: | ---: |
| P3 | 1,669 | 2.369 | 1,669 |
| P15 | 177 | 1.468 | 0 |

In d1 block 4 (zero-based), matched frames went from P3 through intermediate
states to P15. Median GPU time fell from 2.439 ms (P3 through frame 150)
to 1.468 ms (P15 from frame 176). P3 returned after the pause. In d2
block 0, the direction reversed from P15 to P3 by frame 42. The GPU can
slow down again within the same fixed view. These system-wide readings
strongly implicate GPU performance state in the reproduced swings.
The original runs 5 and 6 lack residency data, so their exact states and
any concurrent load remain unknown.

**Warm-up decision.** Keep 30 frames. For each block, skip 30, 60, 90
or 120 frames and take the 114th sorted GPU time from the next 120.
All 14 monitored blocks exceeded 2 ms at every offset. In a control
without IOReport (c1), all 1,680 frames exceeded 2 ms. In five fresh
unmonitored processes (r1–r3, r5, r6), r1 failed at every offset
(2.421 ms at 30, 2.427 ms at 120) and the other four passed at every offset.
In r5, 26 of the first 30 frames exceeded 2 ms, then only one of the
next 120 did. No measured frame triggered a Metal source compile,
binary load, function or pipeline creation in these runs. All six images
per process matched the baseline.

Longer warm-up cannot reliably remove the slow state. Keep slow frames
and the original limit. Use [standalone Game](#standalone-water-presentation)
for gameplay latency.

**Local evidence.** See `Build/WaterTail/` for the temporary patch,
run scripts, frame and residency CSVs, `blocks.py`, `report.py`,
`d1-4.svg`, XML and logs. Exclude r4 and d3 due to concurrent builds.
These diagnostics do not replace the three-process acceptance checks.

#### Standalone Water presentation

2026-12-27, `4f2cd44c7` with temporary probes, same M4 and
[Release Cook](#release-cooked-water-baseline). Rebuilt DurinGame,
Sandbox, SandboxPluginBuild and SandboxGameReceipt together after an
older executable rejected the plugin EngineBuild. Launch through
`./DevTool run --preset MacOS-arm64-Release-DurinGame --project Sandbox/Sandbox.dproject`
with the absolute Cook root and `--exit-after-ticks=630`. Temporarily set
Game.DefaultLevel to `/Game/Levels/WaterBodiesDemo`. Use the default
Sandbox player camera without input, threaded Metal, validation off,
2560×1440, FramePaced, display sync on, two drawables. This covers
source Game with cooked content. Staged delivery remains separate.

Keep normal world ticks and frames in flight. Record raw host intervals,
Water shading draw counts and Metal drawable presented times. In q runs
also record whole-view GPU queries and sample system GPU states every
50 ms plus read overhead. The query affects graph dispatch. Controls
c1–c3 omit both queries and state sampling. Skip 30 frames per stream,
then take 600 consecutive samples (nearest-rank p95 at 570). Use the
interval ending at each measured presentation. Startup and shutdown
callbacks outside this window do not contribute. Require focus, Water
draws and valid presentation timestamps throughout the measured window.

**Local acceptance.** Require a quiet lane and three fresh processes.
For GPU time use the median of run medians and the median of run p95s.
Apply [Graybox headroom](#release-graybox-baseline) to the highest q1–q3
values, capping the resulting 17.2 ms tail at one nominal 60 Hz period.
For each process require presentation p95 ≤17 ms and at least 99% of
intervals ≤25 ms (halfway between one refresh and two). Freeze these
criteria before q4–q6. Calibration and controls required three consecutive
one-second GPU utilization readings ≤8%, verification required four.
Preflight and postflight found no competing builds. No thermal warnings
were reported.

| Metric (ms) | Calibration q1–q3 | Limit | Check q4–q6 | Controls c1–c3 |
| --- | ---: | ---: | ---: | ---: |
| Whole-view GPU median / p95 | 13.506 / 14.769 | 15.2 / 16.67 (one refresh) | 12.880 / 14.459 | Disabled |
| Presented interval, worst run p95 | 16.668 | 17 | 16.668 | 16.668 |
| Intervals over 25 ms | 0 | ≤6 per run | 0 | 0 |

All 5,400 measured intervals had valid timestamps. Two q4 GPU spans
exceeded one refresh without delaying presentation. Each measured frame
had 8 or 10 Water shading commands. Counts varied within q5. GPU p95 during the
first 30 frames ranged from 32.1 to 48.1 ms. Keep startup latency separate.

**GPU states.** Using the [same residency rule](#cooked-water-gpu-performance-states)
on complete GPU spans, matched P6, P8, P10 and P12 medians were 14.761,
13.677, 12.676 and 12.350 ms (93, 352, 167 and 35 views). No sampled
interval fully inside the measured windows showed P3 residency.
Dynamic state changes persisted without reproducing the sustained P3 slowdown. System residency cannot isolate
Water cost. Use the presentation and view criteria above for this M4
playback profile. Keep the 257×257 serialized 2 ms check open as an
independent regression check. Do not transfer thresholds between them.

After removing the probes, rebuilt and reran the same map for 630 ticks.
All 600 measured host frames retained focus at 2560×1440. Raw tick
median / p95 was 16.644 / 17.673 ms. This checks the unmodified game
loop only. Host ticks and displayed intervals measure different events.

**Evidence.** Under `Build/WaterGame/`, retain `probe.patch`, `run.zsh`,
`check.zsh`, `state.py`, `criteria.txt`, `report.py`, `verify.py`,
`results.txt`, raw logs and CSVs. The scripts require fresh output names.

#### Standalone Water memory

2026-12-27, `989478af7` plus a temporary Metal probe. Reuse the
[standalone Water](#standalone-water-presentation) Release build, Cook,
player start, 2560×1440 window and frame pacing on M4. Keep normal
submissions and two drawables. Disable whole-view queries, GPU state
polling and per-frame drains. Require four consecutive one-second GPU
utilization readings ≤8% before launch. Check for other builds and tests
before and after each process.

**Measurement.** Start a sampler at Metal device initialization. Read
`currentAllocatedSize` and Mach `TASK_VM_INFO` with a 1 ms sleep between
reads. Also sample Metal allocation before presentation and in command
completion callbacks before releasing submission owners. Split startup
and play at the 30th present submission and stop counting at the 630th.
Keep the larger allocation peak across both phases. For the sustained
in-flight measurement, require the entire Metal read to fall within a
native command buffer's GPU start and end timestamps on the uptime clock.
No allocation is attributed exclusively to a single command or to Water.

Report Mach graphics ledger charges separately for footprint and
non-footprint categories. Use process high-water marks for physical
footprint and resident set as of the last sample in scope. These include
process startup before Metal initialization. The M4 uses shared memory.
Do not add these overlapping counters or equate allocated bytes with
physical GPU residency. Sampling can miss shorter peaks.

**Local regression budgets.** Take the largest observation per metric
over three fresh runs (a1–a3), add 5% and round up to 8 MiB as in
[Graybox](#release-graybox-baseline). Require every independent check
(b1–b3) to meet all limits.

| MiB | Calibration max | Limit | Check max |
| --- | ---: | ---: | ---: |
| Metal allocation including startup | 339.17 | 360 | 339.05 |
| Metal allocation during active GPU spans in play | 310.84 | 328 | 310.84 |
| Graphics ledger, footprint | 456.36 | 480 | 446.97 |
| Graphics ledger, non-footprint | 35.09 | 40 | 26.53 |
| Process physical footprint peak | 591.81 | 624 | 580.74 |
| Process resident set peak | 149.25 | 160 | 143.64 |

All six runs passed. The sampler observed the startup peak by present
4 or 5. Median sampling gaps were 1.274 ms. The GPU overlap check
covered 3,599 of 3,600 play intervals. Every 120-frame block reached
the same 310.844 MiB allocation peak. All six runs had presentation
p95 of 16.668 ms and no measured intervals over 25 ms.

**Cross-checks.** The first six runs passed automated preflight before
the operator confirmed an exclusive window. During that window, three
more fresh processes (v1–v3) independently passed all six limits.
Their maxima in table order were 339.09, 310.84, 450.88, 29.86, 586.13
and 145.19 MiB. A 250 µs sleep (326 µs median gap) reproduced the same
in-flight peak. A 30 s run held that peak across all 15 blocks of 120
frames and reached 592.14 MiB process footprint. Neither check exceeded
any budget. This bounds the observed workload only. Longer sessions,
other resolutions, level transitions and exact physical GPU residency
remain unqualified.

**Local evidence.** Under `Build/WaterMem/`, retain `probe.patch`,
`run.zsh`, `criteria.txt`, `report.py`, `extra.py`, `verify.py`,
`results.txt`, `coverage.txt`, raw logs and CSVs. Use a1–a3 for
calibration, b1–b3 for checks, then fast, long and v1–v3. The pilot
is excluded. The rebuilt Game completed 630 ticks on the same map after
probe removal. The default map was then restored.

#### Mac feature checks and Water repeat

2026-12-27, `c47858bd4`, same M4, OS, SDK, driver and shader profile as
[Graybox](#release-graybox-baseline). Release Editor for the three
feature fixtures, Release Game for [cooked Water](#release-cooked-water-baseline).
Threaded Metal, validation off, one test job. Six fresh runs per fixture,
30 warm-ups and 120 measured samples each. The desktop remained active.
These are diagnostic observations under the [quiet lane policy](../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
Do not use them to reset budgets or accept a timing gate.

Use the median of three run medians and separately the median of three
nearest-rank p95s in ms. Allocation is the largest sampled Metal device
allocation in MiB. The feature probes sample at command completion before
releasing owners. Water retains its original end-of-frame measurement.

| Fixture | Runs 1–3 median / p95 | Runs 4–6 median / p95 | Max MiB |
| --- | ---: | ---: | ---: |
| Sky recapture | 3.795 / 5.374 | 3.777 / 5.437 | 6.27 |
| Grouped culling | 1.348 / 1.526 | 1.291 / 1.493 | 57.58 |
| Graybox picking | 0.193 / 0.223 | 0.187 / 0.227 | 72.64 |
| Cooked Water | 1.532 / 2.059 | 1.538 / 1.684 | 10.25 |

- **Sky** uses the published GPU duration for a fresh 128² captured-sky
  update, RGB (1, 3, 5). Require a new completion per request and recheck
  energy across all six faces, eight mips and SH9 with the existing oracle.
- **Culling** uses the grouped 96×64 lit fixture with two groups of 64,
  async off, graph diagnostics and output readback. Require 64 visible,
  64 culled and two indirect draws each time. Keep the direct/indirect
  attachment checks outside the loop. Graybox itself still has no eligible
  candidates.
- **Picking** repeats the [Graybox camera](#graybox-rendering-baseline)
  at 640×360. Compare the entire ID map with the original Metal reference
  before the loop and require center ID 1 and background ID 0 on every
  iteration. This covers renderer picking, excluding Editor selection.
- Culling and picking span the first native GPU start through the last
  GPU end observed for the operation, including gaps. They measure the
  fixture paths. Keep the run 6 culling p95 of 2.754 ms visible alongside
  the aggregate.
- **Water** matched all six original file hashes in all runs. The first
  triple exceeded the original 2 ms p95, the second passed. Runs 1 and
  3 had 12 and 7 slow samples, including 2 and 6 after the first 30
  measured frames. Keep the 30-frame warm-up and the original limit.
  No GPU state samples were taken during this repeat.

**Stage 0 disposition.** Retain the existing Graybox and standalone
budgets. Keep Editor Water surface and zone correctness independent from
the cooked performance fixture. No new formal timing thresholds were set
under contention. Native Win64 Vulkan remains unrun because the available
host is macOS arm64 with no connected Windows runner. Reuse the matrix
owners and oracles above on native Windows. MoltenVK only covers the Mac
comparison.

**Evidence.** Under `Build/S0Finish/`, keep the temporary `editor.patch`,
`MetalFrameBaselineTests.mm`, Water patch, diagnostic scripts, raw CSVs,
full logs, XML and `all-results.txt`. Use `MetalSkyLightingTests` and
`MetalFrameBaselineTests` together, then `MetalSceneQualificationTests`
filtered to `*GPUCullingPreservesAttachmentsCountsAndFallback/metal_threaded`.
After probe removal, the Release Editor rerun passed MetalBindingPlanTests
(7), MetalRHIHeadlessTests (51), MetalSceneQualificationTests (16) and
MetalSkyLightingTests (1). Release Game passed CookedWaterBodiesDemoMetalTests.
See `original.xml`, `original-full.log` and `game.xml`.

#### Release Graybox baseline

On 2026-12-26, `0185a2a27` plus temporary measurement code, Apple M4
(10 GPU cores, 16 GiB unified memory), macOS 27.0.1 build 26A434, system
Metal driver, SDK 26.5, Apple Clang 21.0.0 (2100.1.1.101).
`MacOS-arm64-Release-DurinEditor` used `-O3`, `DURIN_WITH_TRACY=0`, SPIR-V
1.5 to MSL 2.0, threaded Metal, validation off, one graphics queue, no
aliasing or capture tool. Use the [Graybox camera and assets](#graybox-rendering-baseline)
at **1920×1080**, GPU culling requested, indirect draws enabled, 2048 per
cascade. Keep the target alive and the world fixed after sky publication.
Use warm caches. Exclude asset preparation, world tick, presentation and UI.

**Measurement.** The operator reserved a quiet interval. Wait for competing
builds and tests to finish. Before each process require four consecutive
one-second device utilization samples at or below 8% on this desktop.
No thermal or performance warnings were reported. The utilization check
supplements the [exclusive lane requirement](../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
Run one process at a time with 30 warmup and 120 measured frames, one
frame in flight. Use the median of the middle pair and nearest-rank p95
(sample 114). The first three processes set the limits before three more
independent processes checked them. All six passed the same output checks.

- CPU measures render-thread frame begin through end submission, excluding
  queue drain. Elapsed time starts at the same point and includes GPU idle
  and RHI thread flush. These intervals overlap GPU work. They measure
  serialized offscreen latency and cannot predict presented frame rate.
- GPU spans the earliest `GPUStartTime` through the latest `GPUEndTime`
  across the frame's submitted Metal command buffers, including gaps.
  The completion handler recorded 13 buffers per measured frame. All 720
  spans were positive and within elapsed time. The original measurement excluded the
  [whole-view RHI query](#metal-view-timing). Keep that selection for comparisons.
- Read `MTLDevice.currentAllocatedSize` and Mach task VM counters after
  each drain, outside timing. Report the maximum sampled value per process.
  Capture RDG statistics and read pixels on a separate subsequent frame.
  The RDG peak is the allocator's lifetime logical high-water mark.
  Retained bytes are the pool snapshot at acquisition. Neither measures
  physical residency. Do not sum these overlapping memory counters.

**Local regression budgets.** Times are median / p95 in milliseconds.
Check the median of three consecutive run medians and separately the
median of their p95s. A single excursion calls for investigation. Use
the highest calibration value for each statistic plus 10% for typical
cost and 15% for the noisier tail, rounded up to 0.01 ms for CPU and
0.1 ms otherwise. This preserves the slower first run and gives less
slack to sustained regressions. These are engineering limits for this
fixture, not device-wide targets or confidence bounds.

| Interval | Run 1 | Run 2 | Run 3 | Limit | Check runs 4–6, median of each statistic |
| --- | ---: | ---: | ---: | ---: | ---: |
| Render CPU | 0.154 / 0.197 | 0.153 / 0.176 | 0.158 / 0.236 | 0.18 / 0.28 | 0.158 / 0.180 |
| Native GPU span | 2.412 / 3.080 | 2.386 / 2.471 | 2.405 / 2.601 | 2.7 / 3.6 | 2.412 / 2.636 |
| Elapsed through drain | 2.798 / 3.462 | 2.763 / 2.849 | 2.796 / 3.164 | 3.1 / 4.0 | 2.811 / 3.022 |

Use a separate maximum for each memory metric in every run. Allow 5%
over the largest calibration observation, rounded up to 8 MiB for page
and pool variation. The stable allocation counters justify tighter
relative headroom than the timing tails. Report process metrics separately
to detect host regressions. They include loaded assets and runtime state.

| MiB | Calibration maximum | Limit | Check maximum |
| --- | ---: | ---: | ---: |
| Metal allocated at frame end | 147.31 | 160 | 147.31 |
| RDG peak active, logical | 58.34 | 64 | 58.34 |
| RDG pool retained, logical | 78.61 | 88 | 78.61 |
| Process physical footprint | 475.30 | 504 | 483.58 |
| Process resident set | 234.11 | 248 | 237.47 |

Every measured frame ended at 154,468,352 Metal bytes. Each diagnostic
graph reported 61,171,200 peak active and 82,426,088 retained bytes,
27 cumulative misses and zero evictions. All six final SRGBA8 readbacks
matched SHA-256 `0715947cb0b30e59b86dcf5c3737a15ba2b8b9d57bf716bfa5f77e9615e05628`.
Require identical output for unchanged inputs. Repeat the reference
alongside candidates under the [comparison protocol](../Development/Build/RenderingPerformanceBaseline.md#authority-and-comparison).
A changed workload needs its own baseline. These limits do not cover
in-flight residency peaks, first-use cost, cooked Water or windowed play.

**Receipts.** Local `Build/MetalS0/` contains `instrument.patch`,
`MetalFrameBaselineTests.mm`, `run.zsh`, `collect.py` and `budget.py`.
The patch adds the completion observer and temporary target registration.
Place the fixture in `Engine/Tests/Native/MetalRHITests/Private/` when
reproducing. The selection was `MetalFrameBaselineTests` case
`FMetalFrameBaselineTests.AuthoredArena`, one test job. Preserve
`r1`–`r6` CSV, XML, full logs, `cal2.txt`, `verify.txt`, `limits.txt` and
`results.txt`. The temporary code was removed. The rebuilt Release
`MetalRHIHeadlessTests` timing lifecycle case passed (`restore.xml`).
That case does not verify elapsed-time accuracy.

#### Metal reassociation cost

2026-12-26, `1ea256067` plus the new `MetalReassociationTests` fixture,
Apple M4, macOS 27.0.1 (26A434), system driver, SDK 26.5. Follow the
[paired measurement protocol](../Development/Build/RenderingPerformanceBaseline.md#metal-floating-point-reassociation).
`MacOS-arm64-Release-DurinEditor` used `-O3`, `DURIN_WITH_TRACY=0` and
validation off. ShaderBuild emitted MSL 2.0 from SPIR-V 1.5. Direct Metal
submission bypassed RHI replay. Both variants retained precise remainder.
The default variant removed only `#pragma clang fp reassociate(off)`.

Three consecutive processes each ran three rounds of 30 warm-up and 120
measured pairs, giving 1080 pairs per workload. Values are nearest-rank
median/p95 GPU microseconds across all samples. The last two columns are
medians of the difference and relative change within each pair.

| Workload | Default µs | Ordered µs | Paired Δ µs | Paired Δ % |
| --- | ---: | ---: | ---: | ---: |
| Display mapping, 1920×1080 | 215.00 / 310.92 | 215.38 / 306.17 | +0.21 | +0.10% |
| FXAA, 1920×1080 | 491.38 / 582.83 | 488.96 / 500.75 | −2.50 | −0.51% |
| GGX prefilter, six faces and eight mips | 1362.50 / 1916.25 | 1393.67 / 1990.25 | +32.46 | +2.33% |
| BRDF LUT, 128×128, 1024 samples | 497.25 / 975.58 | 526.58 / 1033.79 | +29.75 | +5.90% |

**Limits.** GPU exclusivity was unconfirmed. In the third process the
default LUT median rose from about 496 to 742 µs. Use these measurements
for diagnosis only. Splitting by which variant ran first yielded +2.30%
and +2.38% for GGX, +5.91% and +5.88% for the LUT. These observations do
not set a budget or establish a whole-frame regression.

**Outputs.** Every process saw the same RGBA16F channel differences.
Display mapping was identical. FXAA changed 65 of 8294400 channels
(maximum absolute difference 0.007141), GGX 3046 of 524280 (0.001953)
and the LUT 53 of 65536 (0.000977). Both variants selected only instance
0 in the split-origin culling probe. This single case cannot justify a
compute-wide exemption. `Build/MetalOrder-validation.xml` passed separately
with Metal API validation. `Build/MetalOrder-{1,2,3}.xml` identify the retained
work directories. Their `pairs.csv` and `output.csv` files were copied under
`Build/MetalOrder/` alongside `summary.csv`.

**Decision.** Keep the current translator policy. The two per-frame display
passes showed less than 1% paired change. The renderer caches the LUT and
runs GGX during environment updates. The measured extra work on those paths
is about 0.03 ms each when executed. Before adding a per-shader exception,
repeat on a quiet device with frequent sky recapture and measure the cooked
frame critical path. If that cost consumes the frame budget, evaluate an
explicit SkyLighting opt-in to reassociation. Recheck its numerical output,
split-origin culling and both full-frame Water translations. A shader-name
filter or a stage-wide exception would leave other coordinate users exposed.

#### C3–C8 baseline

2026-12-26, `e230994b5` plus the test edits here, same M4 host, SDK, assets,
profiles and Debug Editor preset as above. No backend or shader code changed.
The restrictions below describe implementation policy on this revision.
Native Win64 comparisons remain open.

**C3 — Texture views.** RHI owns `FRHIViewDesc::GetViewInfo` and
`ValidateTextureViewDesc`. Slang reflects the view shape. Command recording
checks that shape and `RHIValidationContext::CheckParameter` tracks the
resolved mip, aspect and physical layer range for reads and UAV writes.
Metal checks allocation in `MetalDynamicRHI.cpp` and the native view in
`TMetalShaderView` and `MakeMetalTextureView`.

| Workload and classification | First boundary and reproducible result |
| --- | --- |
| Cloud density, required sampled 3D | `VolumetricCloud.slang` reads 3D density and writes 2D output. `VolumeMipCopiesPreserveDepthSlices` copies all 32 bytes of RGBA8 mip 1 (2×2×2) and samples both Z centers in threaded replay. Red bytes must be 4 and 180. Passed. |
| Sky filtering, required per-face writes | `EnvironmentLightingResources.cpp` creates 128² RGBA16_FLOAT cubes with eight mips. `SkyLighting.slang` reads a cube and writes a 2D face. `CapturedAndSpecifiedSourcesMatchEnergyAcrossBackends` passed on Metal and MoltenVK in both replay modes. Face 4/5 center RGB tolerance is 0.01, visible sky tolerance is four sRGB codes and oblique SH9 maximum error must stay below 0.05. |
| Arrays and volumes, unsupported combinations | `StorageMipDistinguishesVolumeDepthFromArrayLayers` admits one volume mip or a 2D slice and rejects a layered UAV. Metal rejects 3D and 2D-array storage and sampled cube arrays at the texture query. `ArrayLayersCopyAcrossCubeBoundary` covers transfers only. Vulkan rejects cube arrays and has a separate `PublicTexture3DSamplingAndStorageWrites` gate. See [Stage 2](#stage-2-evidence) for second-cube writes and neighbor checks. |

**C4 — Formatted buffers.** No required renderer use of a typed texel buffer
was found in the reference workloads. The explicit Vulkan fixtures provide
the comparison. Preserve structured and raw consumers during Stage 2.

- RHI and RDG preserve format, role and numeric class. For both SRV and UAV,
  `FormattedRangesUseTexelSizeForBothRoles` resolves six RGBA16_FLOAT texels
  at byte 16 to 48 bytes in a 64-byte parent. Misalignment, overrun and a
  four-byte stride fail. `TexelBindingsRequireMatchingRoleAndNumericClass`,
  `TexelBindingsPreserveFormatAndRejectUnformattedViews` and
  `ShaderViewRolesSurviveBothPayloadsAndRejectLegacyStorage` passed.
- The following rejection path applied only at Stage 0. `SlangShaderCompiler.cpp` rejects each
  reflected texel role before MSL translation. `MetalRejectsEachTexelBufferRoleBeforeTranslation`
  identifies the offending input or output. `BuildMetalBindingMap` also
  refuses both roles, so `PrepareMetalBindings` cannot provide a valid plan.
  Direct R32_UINT creation reaches the terminal guard in `TMetalShaderView`
  even after logical validation succeeds (`RejectsUnsupportedShaderViews`).
- Vulkan checks format features, offset alignment and element limits in
  `VulkanTexture.cpp`. `FVulkanBuffer::UpdateView` replaces the native view
  and its ID after renaming. Retain the [compute and graphics discard cases](Archive/2026-12/RHIResourceViews.md#vulkan-extension-qualification-at-4879b634b)
  as historical references. See [Stage 2](#stage-2-evidence) for current
  Metal readback and lifetime coverage.

**C5–C8 — Graphics and execution.** These paths reuse the shader bindings
above. Queue and memory policies have no separate shader permutation.

| Owner and classification | First boundary and acceptance |
| --- | --- |
| C5 MetalRHI, required D32 and picking | `D32DepthRejectsFarDraw` preserved green and depth 0.25 at all 8×8 pixels. `AuthoredHitProxyIdsMatchVulkanThroughProductionRHI` matched RG32_UINT bytes across both Mac backends and replay modes, including zero outside the 2×2 scissor. |
| C5 MetalRHI, Stage 0 only | Before [Stage 3](#stage-3-evidence), `RejectsUnsupportedShaderViews` verified structurally valid D24S8, D32S8 and 2×/4× RGBA8 targets fail exact admission. Vulkan maps distinct depth formats. Metal pass encoding rejects resolves. `MetalPipeline.cpp` rejects stencil, non-default multisampling, non-fill modes, depth clamp and non-unit lines. Raster alternatives remain unverified on hardware. |
| C6 RHI, required | `PipelineTargetsIgnorePassActionsButKeepDepthAccessAndResolve` and `GraphicsPipelineKeyCanonicalizesInactiveState` verify equal keys across pass actions and separation by depth access, resolve, format and sample count. `DepthArrayLayersDrawIndependently` binds a Load pipeline in Clear passes and reads 0.125 on all three layers. Validation calls `IsCompatibleWithPass`. The comparison was duplicated until [Stage 3](#stage-3-evidence). |
| C7 RenderCore and RHI, required serial fallback | `RDGCompile.cpp` requires independent compute, transitions, handoffs and applicable allocator support. Validation follows the physical queue. `DeviceAndSingleQueueInitializeInBothExecutionModes` confirms Metal maps both roles to queue zero, advertises no Vulkan synchronization2 and keeps both submissions pending through CPU flush. After GPU submit, waiting on the second completes both. Native async overlap remains conditional. |
| C8 Renderer and RHI, required independent fallback | Metal inherits false from `RHISupportsTransientAliasing`. `GraphAliasingSharesOnePoolEntryAcrossExecutions` preserves two planned handoffs with support disabled, runs all three callbacks and records no alias source or extra alias creation. `PhysicalAliasingRecordsAcquireBeforeFirstUseAndPreservesIndependentFallback` checks zero native alias barriers on fallback. The earlier scene receipt covers equal pixels at widths 96 and 112. No heap benefit measured. |

**C8 decision.** The previous null-on-failure text contradicted
`DynamicRHI.cpp`, `VulkanTexture.cpp` and `VulkanBuffer.cpp`. The
[alias contract](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md#experimental-transient-aliasing)
now locates fallback in `FRendererRDGAllocator::Acquire` before creation.
Vulkan retains the original allocation owner for distinct handles.
Stage 6 must prove compatible placement before committing to a Metal alias.
If that needs a per-pair query, RHI owns the shared change across backends.

**Receipts.** Under `Build/`, `ParityS0-views-{on,off}.xml` passed
MetalRHIHeadlessTests and MetalSkyLightingTests outside the sandbox with
validation on and off. Reuse `ParityS0-{on,off}.xml` for unchanged scene
inputs. The CPU tests used the default validation setting.

- `ParityS0-contracts.xml` passed RHIResourceViewValidationTests,
  RHIResourceTransitionValidationTests and ShaderFormatTests. Its shader
  source policy failure identified stale fixture coordinates. Verified
  `CheckSlicedSamples` slots 0–3 and the native Vulkan sampling layout 0–12
  against their callers and updated only those exact exceptions.
- `ParityS0-reflection.xml` passed RenderShaderContractTests and
  RHICommandListTests. `ParityS0-policy.xml` rechecked the source policy
  after the last test edit. `ParityS0-layout.xml` passed RenderContractTests
  and RenderShaderCacheTests. `ParityS0-allocator.xml` passed RendererRDGAllocatorTests.

### Stage 1: Unify device capabilities and descriptor admission

Requires Stage 0 C1/C2. Outcome is consistent feature selection before allocation.

- [x] Split device probing and format policy out of `MetalDynamicRHI.cpp`.
  Consolidate native format mapping, attachment checks and descriptor creation
  around the profile. Cover dimensions, usage intersections, samples, filtering,
  blending, storage, BC support, same-format views and binding limits.
- [x] Keep structural validation in RHI. Share limits between the snapshot
  and exact queries. Diagnose failed creation with the logical name, normalized
  description, rejected requirement and device. Use the existing exact query
  for the directional shadow atlas before allocation.
- [x] Exercise valid, invalid and valid-but-unsupported cases with validation
  on and off. Check query allocation and native formats for representative
  resources, including the distinction between R32 float rendering and filtering.
- [x] Audit optional feature fallback before RDG compilation. Existing
  descriptor queries and capability fields cover the decisions below.
- [x] Share row and image pitches between transfer validation and Metal
  encoding. Keep linear buffer view alignment separate.

#### Stage 1 evidence

UE 5.8.4 Mac `MetalRHI.cpp` sets the 16384 texture limit and qualifies float
filtering separately. `MetalTexture.cpp` translates texture usage into native
creation parameters. Durin keeps device facts in `FMetalDeviceProfile` and
resolves a value-only texture plan for both queries and creation. See the
[admission contract](../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#texture-validity-and-support).
The 2048-layer cap now counts faces for cube arrays too. The last whole
group is 341 cubes (2046 faces). The former check allowed 2048 cubes.
The shadow atlas can use the larger 2D limit when its layout requires it.

On M4 arm64 Release Editor, RHI initialization, Metal headless, binding,
sky, scene, Water surface and Water zone passed 93 cases with validation on
and the same 93 off. Boundary queries left Metal's allocated byte count
unchanged. Small native D32 arrays, R8 volumes, RGBA16 float storage cubes
and RGBA8 copy cube arrays preserved type, format, depth and layer units.
RGBA8 storage cubes were rejected at Stage 1. Maximum extents were query-only.
A synthetic profile without float filtering still admitted Water's sampled
R32 float target. Threaded Release Game with validation on passed
`CookedWaterBodiesDemoMetalTests` using the existing cooked content.
This run did not measure performance or qualify native Win64 Vulkan.

#### Optional features and transfers

UE 5.8.4 checks platform, scene and material eligibility in
`ShouldRenderVolumetricCloud` before cloud setup. Durin checks each
optional target with the same descriptor factory used for allocation.
Feature owners retain the fallback decision. A pool miss still requires
successful creation.

| Feature | Decision before allocation |
| --- | --- |
| Clouds | Try the compute target, then an allowed fragment target. Preserve the scene if both routes fail or the composite is unavailable. Missing history leaves the spatial result. |
| Cloud and contact shadows | Try the allowed compute and fragment routes. Use visibility one if neither works. Explicit contact route preferences still apply. |
| GTAO and directional shadows | Check native and resolved AO extents and the sampled depth atlas. Omit unavailable contributions. |
| Sky lighting | Check filtering, the storage cube and any needed LUT. Mesh capture additionally requires both capture attachments. Report unsupported before starting a generation. |
| Picking and inspection | Check ID and depth together. Reject unavailable post-process and PNG outputs. A missing float capture fails through capture completion without reducing precision or replacing the display. |
| GPU culling, occlusion and transient resources | Existing indirect, storage and dispatch limits, queue topology and alias admission retain direct draws, serial execution or independent allocations as applicable. |
| Scene color, Bloom and Water | The required RGBA16 float scene target covers smaller sampled Bloom color targets. Water snapshot formats remain required for the Water workload. |

UE Metal texture updates use format blocks for row arithmetic and apply
linear view alignment when creating buffer-backed textures. The
[portable copy contract](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md#portable-copy-contract)
now supplies Metal blit pitches in both directions. Tests cover a 28-byte
RGBA8 row with a four-byte offset on hardware and tight and padded BC1
array footprints in RHI. Direct BC buffer copies remain outside Metal
admission. BC uploads and readbacks use the existing packed paths.

On M4 arm64 Release Editor, RHI transfer validation, render contracts,
Editor rendering, Metal headless, scene, sky and Water surface passed
457 cases with validation on and 457 off. Cold-cache route tests cover
a rejected target with no shader payload. The Metal profile test rejects
RGBA32 float display targets while accepting RGBA16 float. The unsupported
capture path was audited in code without an end-to-end capture request.
Threaded Release Game passed the cooked Water test with validation on.
Native Win64 Vulkan and performance sampling were outside this run.

### Stage 2: Complete texture views and typed bindings

Requires Stage 1 and the relevant view migration. Outcome is consistent data
through allocation, binding, execution, copies, readback and retirement.

- [x] Cover 2D arrays, cube arrays, 3D sampled and storage mips, individual
  faces, BC tails and pitched copies. Separate physical layers from volume
  depth in shared descriptors and RDG tracking.
- [x] Check typed SRV and UAV format, stride, range and device alignment.
  Preserve roles and slots through reflection, MSL, binding plans and compute
  replay. Reject incompatible profiles and test disabled device admission.
- [x] Verify exact integers, float tolerances, nonzero offsets and mips,
  second-cube faces, untouched neighbors, deferred view replacement and
  cancellation. Run shader qualification and Cook tests.
- [x] Exercise typed graphics bindings and load a typed shader through a
  packaged Game library. Check physical backing changes on rename-capable
  backends separately from replacing a caller's view reference.

#### Stage 2 evidence

2026-12-27, Mac arm64 Release. UE 5.8.4 Apple MetalRHI
`MetalUAV.cpp` uses native buffer-backed texture views. Here RHI resolves
the logical range and each backend shares one device check between the
support query and creation. Metal aligns the row within the allocation
without increasing shader-visible width. The initial limit of 16,384
texels is a policy cap. A zero format alignment disables the view.
Structured and raw views retain their buffer slots.

Native texture buffers require MSL 2.1 in SPIRV-Cross. Both source and
offline profiles changed identity. Rebuild existing Metal cooked libraries.
`TypedBuffersAndLayeredMipsRoundTripThroughCompiledShaders` ran both
profiles in inline and threaded modes. It checked R32_UINT at byte 256,
R32_FLOAT within 1e-5, faces 6–11 at mip 1, the face 5 sentinel, both
volume slices and untouched buffer bytes. RDG tracks the selected faces
as a 2D array. Metal writes use ordered copies into fixed backing. The
test replaces the caller's SRV before replay and drops a recording without
submission. Physical renaming remains a separate lifetime test.

Editor and Game built all production targets. Editor passed 966 cases
across 17 targets with validation on and 391 across six targets with it
off, including Metal headless coverage in both runs. A fresh 16-package
WaterBodiesDemo Cook passed Release Game loading and rendering with
threaded validation on and inline validation off. Water exercises the
new library profile but has no typed shader. Native Win64 Vulkan and
performance sampling were outside this run.

##### Typed graphics and lifetime

2026-12-27, Apple M4, Mac arm64 Release at `8deda6b1a` plus this test
and build configuration change. Set `DURIN_TYPED_GRAPHICS_COOK_DIR` to
the same scratch directory for `MetalTypedGraphicsTests` in Editor and
then Game. Editor compiles the Slang vertex and fragment stages and writes
a standalone Game-profile library under `MetalTypedGraphics`. Game links
without ShaderBuild. Both open the file through `FShaderCookedLibrary`,
load the feature request, close the library and draw from loaded stages.
This fixture keeps test shaders out of the product inventory.

The graphics test passed in Editor and Game with RHI validation both on
and off. Each invocation ran inline and threaded. The validation-on Editor
run passed 215 cases across eight targets, including shader compilation,
Cook integration, library decoding and Metal headless regression tests.

- One parameter update binds the R32_UINT SRV to both stages. Three draws
  use the original value, an ordered update to the same view, then a new
  parent and view. Pixel bytes are (17,34,0,255), (51,68,1,255) and
  (85,102,2,255). The fragment UAV writes three matching packed words at
  byte 256 with a write barrier between passes. All other words retain
  their sentinel.
- Cancelling a recording restores both view reference counts. After the
  caller releases the views, weak native references to the original
  buffer, SRV texture and UAV texture remain live after replay and before
  GPU submission.
  All three clear after shutdown and autorelease pool drain.
- UE 5.8.4 `FMetalRHIBuffer::SwitchBuffer` updates linked views when the
  allocation changes. Durin Metal keeps fixed backing. On MoltenVK,
  `DiscardUpdatesBoundBuffersAndTypedWritesSurviveReadback` and
  `GraphicsCacheFollowsRenamedTexelBufferAcrossPasses` passed with RHI
  validation on. These check actual discard renaming. Native Win64 Vulkan
  remains a separate platform check.
- The Vulkan test targets compiling Slang sources now share the production
  SPIRV-Cross revision with the RenderCore tests. Both Vulkan targets built.
  The [application host](../Development/Build/NativeTests.md#application-hosted-tests)
  passed both self-tests.

### Stage 3: Complete attachment and graphics state semantics

Requires Stage 1. Can proceed alongside Stage 2 for existing views. Outcome is
correct pass reuse and equivalent raster output.

- [x] Move C6 comparison into one tested RHI operation used by both backend
  checks and Metal command binding. Distinguish pipeline identity from encoder
  state. Test Clear then Load reuse and deliberate format, access, resolve and
  sample mismatches.
- [x] Implement selectable D32S8, independent depth and stencil actions, plane
  views, front/back operations, masks, references, clear and readback. Cover
  read-only transitions. Exercise supported 2x/4x and other advertised MSAA
  counts across texture creation, pipeline compilation, render pass resolve,
  store policy and sampling. Gate depth resolve separately from color resolve.
- [x] Encode wireframe and depth clamp where supported. Verify reset after
  pipeline and encoder switches. Keep unsupported widths explicit. Reject
  unsupported combinations before native pipeline creation.
- [x] Exit on depth occlusion, stencil masks, edge coverage, preserved cascade
  regions, resolve destination ranges and picking IDs in both replay modes.
  Verify cache reuse for compatible passes and separation for incompatible ones.
- [x] Extend RDG attachment declarations and dependency tracking to express
  color resolve destinations and independent stencil actions before exposing
  them to graph-owned rendering features.

#### Stage 3 evidence

2026-12-27, Apple M4, Mac arm64 Release. UE 5.8.4 MetalRHI
`MetalPipeline.cpp`, `MetalStateCache.cpp` and `MetalCommandEncoder.cpp`
separate attachment identity, resolve storage and encoder raster state.
Durin now uses [one attachment resolver](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md#render-pass-attachments)
for validation, Metal and Vulkan. `IsGraphicsPipelineCompatibleWithPass`
checks pass compatibility. The cache tests reuse a pipeline across Clear
and Load, distinguish formats and reject depth access, resolve and sample
mismatches. Invalid resolve extents, missing targets, overlaps and
out-of-bounds layers fail before encoding.

Release Editor passed 679 cases with validation on and 679 off across
RHICommandListTests, RHIPipelineCreationTests, RHIResourceViewValidationTests,
RenderContractTests, MetalRHIHeadlessTests, MetalSceneQualificationTests,
MetalSkyLightingTests and MetalTypedGraphicsTests.
Release Game passed CookedWaterBodiesDemoMetalTests against the existing
Stage 2 Water Cook and MetalTypedGraphicsTests against the freshly generated
library with validation on.

- `ColorResolvePreservesSelectedMipLayerAndCoverage` stores and resolves
  2× and 4× RGBA8 targets, then loads and resolves them again with source
  discard. A shader reads mip 1 of layer 1. The edge includes fractional
  coverage and layer 0 retains its marker. Color resolve has an explicit
  destination. The current pass descriptor has no depth resolve operation.
- `StencilPlanesPreserveMaskedFacesAcrossDepthClearAndReadOnlyPass` reads
  depth 0.5 and stencil 0xa5/0xa3 through separate D32S8 views. A masked
  read-only test accepts only the first half. The existing RDG D24S8
  depth-only range exposed an overly strict combined-plane check. Depth-only
  selection now excludes active stencil actions and Metal preserves stencil.
- `DepthAtlasLoadsPreserveEarlierCascadeAndRejectFarFragments` reads
  0.25, 0.75 and untouched 1.0 across overlapping scissor regions.
  `RasterModesResetBetweenPipelinesAndEncoders` checks line fill, solid fill,
  clamp and clipping. The hit-proxy test compares exact picking bytes with
  MoltenVK. These GPU tests cover inline and threaded execution.

UE 5.8.4 `RenderGraphBuilder.cpp` and `RenderGraphPass.cpp` enumerate resolve
destinations and the depth and stencil planes separately. Durin follows that
model in [RDG attachment declarations](../Runtime/Rendering/Pipeline/RenderGraph.md#runtime-attachment-boundaries).
The resolve destination uses the existing RHI color attachment access. Its
selected range remains produced when the multisample source is discarded.
Resolve passes retain their encoder boundary. Depth and stencil share access
and have independent load and store actions.

`GraphResolvesStencilTestAfterIndependentDepthClear` clears D32S8 stencil
to 0xa5, clears depth in the next pass and draws through an equal stencil
test. All 64 resolved pixels read back white in inline and threaded Metal.
Graph tests verify culling, missing producers for discarded planes and
unwritten mips, invalid resolve pairs, capture paths and the native boundary
before a subsequent multisample load.

Both Release Editor and Game built all targets. RenderContractTests,
MetalRHIHeadlessTests, MetalSceneQualificationTests and MetalSkyLightingTests
passed 379 distinct cases per validation mode. The validation-on run included
a separate follow-up for the resolve boundary. CookedWaterBodiesDemoMetalTests
and MetalTypedGraphicsTests passed on threaded Metal with validation enabled
using the existing cooked assets. Native Win64 Vulkan and performance sampling
were outside this run.

### Stage 4: Qualify shared scenes and cooked content

Requires Stages 2–3 for full acceptance. Stage 0 brought forward Water fixture extraction.
Outcome is a common correctness suite with independent native runners.

- [x] Reuse existing scene qualification helpers. Split platform setup out of
  WaterSurfaceRenderingVulkanTests, WaterZoneVulkanTests and the cooked demo
  fixture. Keep Vulkan-specific assertions in their native targets. Add Metal
  runners with the same scene, capture points and failure checks.
- [x] Verify GrayboxStage15 shadows, picking, post processing, sky lighting,
  culling counts and fallback. For WaterBodiesDemo assert both water passes,
  sampled background depth and water color contribution. Compare ocean, lake,
  upstream and river mouth at 0.75 s and 2.5 s. Preserve the existing 1 mm
  height bound and river priority. Test zone removal and missing dependencies.
- [x] Run MetalSkyLightingTests, MetalSceneQualificationTests,
  MetalShaderCookIntegrationTests and MetalCookedScenePreparationTests where
  applicable. Open both Editor maps through real presentation. Cook and launch
  standalone Game from the selected output without authoring dependencies.
- [ ] Exit on matching semantic probes and bounded image differences on both
  native hosts. Retain reference, actual and difference images on failure.
  A fallback map, missing pass, skipped case or runtime shader rebuild when
  prepared resources are required fails the gate.

#### Stage 4 evidence

2026-12-27, base `03e69f1be` plus these changes, Apple M4, macOS arm64
Release Editor and Game. The local UE 5.8.4
`InstanceCulling/InstanceCullingContext.cpp` selects indirect work for
scene ranges, multiple instances and forced culling. Durin keeps the five
authored Graybox actors on their original route and adds an eligible range
in memory for a second view. No map or production culling rule changed.

**Editor.** Run `GrayboxSceneQualificationTests`, `WaterBodiesDemoSceneTests`,
`WaterSurfaceRenderingMacTests` and `WaterZoneMacTests` with `./DevTool test`
and the Release Editor preset. Set `DURIN_RHI_BACKEND` to metal or vulkan.
Pair threaded execution with validation on and inline with validation off.
Set `DURIN_TEST_KEEP_WORK=1`. Copy the first Metal threaded run's
`Graybox` and `WaterDemoFrames` directories under one reference directory.
Set `DURIN_SCENE_REFERENCE_DIR` to its absolute path for subsequent processes.
Without that input only the local semantic checks and capture run. The
comparison requires every reference file and preserves actual, reference
and absolute difference images on mismatch.

- All four combinations passed seven cases each, with 18 comparisons per
  combination. The [Graybox camera](#graybox-rendering-baseline) produced
  three shadow cascades and post processing. With any changed RGB code
  counted, disabling shadows changed 16,707 floor pixels, disabling the sky
  light changed 31,167 and disabling FXAA changed 5,928 pixels. EV +1
  brightened the floor center. Picking IDs matched exactly. The maximum
  per-channel difference was one code against a one-code limit. Metal
  replay matched exactly.
- The [GBuffer probe](../Runtime/Rendering/Pipeline/GBuffer.md) submitted one
  indirect draw. Its GPU arguments reported 32 visible and 32 culled out
  of 64. Both disabled-culling and expanded direct controls matched all
  instanced bytes. The unchanged map had zero indirect draws.
- The shared Water map checked snapshot, nearest depth, shading inputs,
  wet and dry color, ocean, lake, upstream, river mouth and river priority
  at 0.75 and 2.5 seconds. Zone removal removed the water passes.
  `WorldTests` passed `WaterBodiesDemoRequiresWaterContentMount`. The separate
  WaterZone height fixture measured 0.003 mm against 1 mm. The maximum
  absolute RGBA16F channel difference was 0.00048828125 against 0.001.
  Both wet images peaked at 0.000244141 after the sky readiness check.
- MetalSkyLightingTests, MetalSceneQualificationTests,
  MetalShaderCookIntegrationTests and MetalCookedScenePreparationTests
  passed. The prepared draw checks retain the no-runtime-rebuild assertion.

**Corrections.** MoltenVK 1.3.334 (driver 0x28a1) lost coverage at pixel
128 after the first far shift. Both on-demand Fast Math and a local
`precise` origin failed. [MoltenVK configuration](../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#instance-negotiation)
now selects Fast Math Never. Performance impact remains unmeasured.
A synchronous inline readback also woke while token 66 was still Submitted.
The [queue wait](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#completion-domains)
now drives retirement until publication or timeout, following UE's
`VulkanSubmission.cpp` interrupt processing loop. The repeated readback
test passed inline and threaded. The original WaterSurface failure passed
on replay.

**Game and presentation.** Cook both map roots together for macOS Release
into `Build/MetalS4/Cook` with the Release Editor host. The cook published
16 packages with no hits or omissions. Set `DURIN_WATER_DEMO_COOK_DIR`
to that absolute output. `CookedWaterBodiesDemoMetalTests` originally
captured a black dry background. Both hosts now initialize default materials
and wait for the sky and the SeaBed and InlandBed proxies. All six images
matched the Editor exactly in both replay modes.

Run Sandbox through `./DevTool run` with the respective Release preset and
`--exit-after-ticks=120`, adding the absolute `--cook-root` for source Game.
Temporary probes verified successful map opening and positive drawable
presentation times after opening. On threaded Metal with validation on,
Editor presented 119 Graybox and 121 Water drawables. Game presented 119
for each map. Project startup settings were restored and both hosts rebuilt
without probes. Staged delivery remains separate.

**Artifacts and outstanding gate.** Local `Build/MetalS4/` holds
`Reference/`, `Actual/`, `BeforeBedFix/`, launch logs and the `metalT`,
`metalI`, `vkFinalT`, `vkFinalI`, `gameT`, `gameI`, `queue`, `world` and `mt`
receipts. No required case skipped. Native Win64 Vulkan is unavailable
on this Mac. Repeat with the shared map targets, Windows Water runners
and a Win64 Cook before accepting the two-host gate.

### Stage 5: Make encoding and submission observable

Requires Stage 1 and the relevant transition and validation contracts. Land
diagnostics early enough to measure Stages 6–7.

- [x] Carry RDG labels through command buffers and render, compute and blit
  encoders. Reopen active regions after encoder changes. Track timing validity,
  resource bytes, PSO creation, cache reuse, queue waits and completion latency.
  Preserve low-overhead disabled behavior and unsupported timestamp reporting.
- [x] Exercise direct-queue FIFO, cross-list transitions, compute-to-graphics
  visibility, abandoned lists, delayed completion, repeated observation,
  device failure and shutdown. Keep CPU recording parallelism independent
  from GPU queue topology. No global idle wait in the normal render path.
- [x] Exit with balanced native capture labels, no leaked queries or payloads,
  ordered readbacks and unchanged output under inline and threaded replay.
  Compare diagnostics off/on and validation off/on independently.

#### Stage 5 evidence

2026-12-27, base `23ba507ca` plus these changes, Apple M4, macOS arm64
Release Editor and Game. UE 5.8.4 `MetalCommandEncoder.cpp` retains logical
groups across native encoders. `MetalSubmission.cpp` observes GPU times
at completion. Durin records names on the RDG pass list, restores them
per Metal encoder and shares one completion path across the direct queue,
presentation and staged transfers. See the [diagnostic controls](../Runtime/Rendering/RHI/RHIDiagnosticsAndConformance.md#diagnostic-configuration-and-lifetime)
and [snapshot units](../Runtime/Rendering/RHI/RHIDiagnosticsAndConformance.md#aggregate-snapshot-and-reset).
There is no new queue, profiling fence or frame idle wait.

**Regression cases.** The old timing pool admitted page two at allocation
and rejected it at replay. Check device identity across all pages.
`GPUTimingAcrossSubmissionsIsReusableAndDrainsAtShutdown` executes query
257, checks two nested labels on both marker encoders, reads the result
twice, resets counters with live queries, then checks zero live queries
and outstanding payloads after release. It reuses a slot before shutdown.
`NativeLabelsReopenAcrossEncoderChanges` reads native command buffer and
encoder labels and checks balanced group calls. No Xcode capture is required
to run this test. `NativeFailureReleasesOwnersAndClosesTimeline` injects a
failed completion without forcing a device reset. The delayed completion
case gates a real command buffer on a shared event, observes timeout and
checks retained resources, ordered data and shutdown.

`UploadThenCopyRetainsBuffersUntilGPUCompletion` abandons a recording,
queues an upload list, transitions and copies on the following submission
and checks both tokens and exact bytes. The RDG upload test checks
observer/upload/observer replay. The scene suite checks compute culling
through indirect graphics, fallback and attachment contents. The cooked
preparation test checks graphics and compute cache creation and hits.

**Reproduction.** Run `./DevTool build all` with
`--preset MacOS-arm64-Release-DurinEditor` and then use the same preset
for `./DevTool test MetalRHIHeadlessTests MetalSceneQualificationTests`.
Set `DURIN_RHI_DIAGNOSTICS` and `DURIN_RHI_VALIDATION` independently
to `on` or `off` in fresh processes. Receipts are under `Build/MetalS5/`,
named `final-<diagnostics>-<validation>.xml` with matching detail logs.
The scene target covers inline and threaded Metal and MoltenVK. The
headless target checks transfer bytes, render masks, query state, latency
and balanced labels. The diagnostics-off checks require no automatic
regions or Metal diagnostic counters while explicit queries remain usable.

Each of the four combinations passed all 61 headless and 16 scene cases.
Expected transfer bytes, attachment masks, indirect results and readbacks
matched in every configuration. Both switches on passed 823 cases across
those targets and
`RHICommandListTests`, `RHIInitializationTests`, `RenderContractTests`,
`RendererSceneContractTests`, `RendererRDGAllocatorTests` and
`MetalCookedScenePreparationTests`. The first run found a null state
during context detachment and strict recording fixtures rejecting pass
markers. Detachment now clears label ownership before dropping the device.
The fixtures check balanced scopes without changing barrier expectations.

Both Release `all` builds passed. The `MacOS-arm64-Release-DurinGame`
headless target passed 55 cases with both switches on (`game.xml`).
With `MTL_DEBUG_LAYER=1` and both switches on, Release Editor reported
Metal API Validation enabled and passed six focused cases (`native.xml`) covering
native label reopening, deferred uniform dispatches, cross-list upload,
graph stencil resolve, multipage timing and delayed completion. These
checks inspect native properties and group accounting without an Xcode
capture. No timing budget was inferred. Native Win64 Vulkan remains
unverified on this host.

### Stage 6: Qualify private heaps and transient aliasing

Requires Stages 2 and 5. Outcome is safe reuse with a measured memory benefit.

- [x] Separate upload, readback, dynamic and device-only allocation classes.
  Implement private heap pooling using native size, alignment, storage and
  hazard requirements. Measure residency, fragmentation and peak live bytes
  against independent allocations before permitting overlapping placements.
- [x] Integrate RDG lifetime intervals through the experimental aliasing API.
  Prove last use happens before acquisition across all queues. Retain backing
  owners through GPU completion. Test whether overlapping placement satisfies
  C8. If it cannot, keep independent resources and record the required shared
  migration. Never use early `makeAliasable` as a lifetime shortcut.
- [ ] Exit on equivalent aliased and independent scene output, no reuse under
  delayed completion, correct cancellation and allocation-pressure fallback
  before alias creation. Verify no alias factory call on unsupported placement.
  Enable the optimization only after the Stage 0 memory and timing budgets
  pass. Record an unsupported result separately from a qualified implementation.

#### Stage 6 evidence

2026-12-27, base `90f35dede` plus these changes, Apple M4, macOS arm64
Release. UE 5.8.4 `MetalBuffer.cpp` uses device-gated heap pages, tracked
hazards and native size/alignment. UE `MetalTexture.cpp` also exposes
`MakeAliasable`. Durin retains both native objects for C8 and never
relinquishes live storage early. The installed SDK's `MTLHeap.h` describes
heap-wide tracking and implicit aliasing for overlapping placement ranges.
See the [allocation contract](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md#experimental-transient-aliasing)
and [retirement rules](../Runtime/Rendering/Pipeline/RenderGraphExecution.md#transition-and-execution-contract).

**Controls and measurements.** Use `./DevTool test` with
`--preset MacOS-arm64-Release-DurinEditor`, `DURIN_RHI_DIAGNOSTICS=on`,
`DURIN_RHI_VALIDATION=on` and `MTL_DEBUG_LAYER=1` for the native Metal cases.
The qualification settings use 4 MiB automatic pages and a 32 MiB combined
cap per device. These are bounded experiment settings. They have not been
tuned for production. Receipts and detail logs are under `Build/MetalS6/`.

- Before overlapping placement, `AutomaticPagesRespectNativeLifetimeAndPressure`
  filled four private 1 MiB buffers. Both independent and automatic paths
  added 4,194,304 device bytes with 4,194,304 live bytes. Process RSS was
  143,785,984 bytes for both in the first run (`pool-details.log`). RSS
  includes other allocations and cannot establish physical GPU residency.
  Holding a native reference prevented replacement on a full page. Releasing
  alternating buffers left 2 MiB free with a 1 MiB largest aligned block.
  Reuse succeeded and live bytes returned to zero. Automatic packing alone
  demonstrated no byte saving.
- `PlacementHandoffPreservesOutputAndRetiresAfterGPUCompletion` used distinct
  32 MiB buffer handles over offset zero of one tracked placement heap.
  Both inline and threaded runs measured 64 MiB logical, 32 MiB reserved
  and a 32 MiB device increase (`handoff.xml`). A shared event delayed
  completion. The full budget denied another root until completion and
  deferred release. Ordered copies preserved 17 and 29. This measures a
  single chain. See the [map comparison](#standalone-map-memory-comparison)
  for whole-device allocation peaks. The [Stage 7A Release follow-up](Archive/2026-12/MetalRHIArchitectureAlignment.md#stage-7a-release-comparison)
  on `b3d97fe20` reproduced intermittent late placement expiry after the
  resource flush with blit reuse both enabled and disabled. Ordered output
  remained correct. [Stage 7B](Archive/2026-12/MetalRHIArchitectureAlignment.md#stage-7b-evidence)
  moved recorded resource lifetime to the submission and verified 400
  gated handoffs without a late release.
- `RendererRDGAllocatorTests` covers a refused root with no alias factory
  calls, serial borrowing before and after terminal completion, failed and
  unpublished work. `RenderContractTests` checks queue frontiers, excluded
  exports and handoff order. `RHICommandListTests` covers cancellation.
  The serial fix supplies a completion proof for alias roots even when
  graphics and compute use the same physical queue.
- Run `MetalSceneQualificationTests '*metal*'` with `DURIN_METAL_HEAPS=pool`
  and `placement`. Both runs passed eight cases (`pool-scene.xml`,
  `placed-scene.xml`). Inline and threaded output matched independent
  pixels at widths 96 and 112. The automatic pool reported zero physical
  aliases. Placement realized 7/7 and 2/2 planned handoffs respectively.
  Peak active logical bytes remained 184,320 and 215,416 across modes.

**Final verification.** Both arm64 Release presets built `all`. With
`DURIN_METAL_HEAPS=placement` and Metal API Validation enabled,
`MetalRHIHeadlessTests` passed 64 Editor cases with RHI validation on and
58 Game cases with RHI validation off (`final-headless.xml`, `final-game.xml`).
`AbandonedTextureChainReturnsPlacementWithoutSubmission` checks direct
placement, rejected MSAA admission and cancellation without GPU submission.
The eight Metal scene cases passed again with both layers on (`final-scene.xml`).

**Cross-backend checks.** With `DURIN_METAL_HEAPS=placement`, portable
validation and the Metal debug layer off, all 16 Metal and MoltenVK scene
cases passed (`paired.xml`, `final-paired.xml`). This includes both replay modes and the physical
handoff checks. With both validation layers on, the Editor allocator,
command-list, render contract and cooked preparation suites passed 10, 258,
303 and 1 cases respectively (`placed.xml`). That run also exposed a stale
headless assertion that the Metal capability was always false. The test
now distinguishes the three allocation modes.

**Open gates.** Keep private heaps and scene alias planning off by default.
Repeat Stage 0 budget qualification before enabling either. The M4 results
do not establish native Win64 Vulkan behavior. `VulkanQueueQualificationTests`
passed both `NativeAliasingPreservesBuffersAndImagesAcrossGraphs` modes
(`vk-alias.xml`). Six unrelated split-event cases require `bSplitBarriers`,
which MoltenVK does not advertise (`serial.xml`). The application-hosted
Vulkan integration target is disabled in this preset.

**MoltenVK retirement follow-up.** On 2026-12-27 at base `60479f50b`,
`MTL_DEBUG_LAYER=1` reproduced destruction of a 1×1 RGBA8 cube view
still used by `vkQueueSubmit` with private heaps off (`vk-repro.xml`).
UE 5.8.4 `VulkanMemory.cpp` and `VulkanSubmission.cpp` join one
end-of-pipe signal per queue before deletion. Durin already used that
join. Temporary instrumentation observed a reached timeline value with
the same marker's native fence still pending (`vk-gate-details.log`).
The [completion contract](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#payload-resource-ownership)
now requires MoltenVK to complete both before releasing the batch.
No per-frame idle wait or texture-specific retention was added.

Final Editor Release checks with Metal API Validation and diagnostics on
(`Build/MetalS6/`) passed without skips on the M4 single physical queue.

- `MetalSceneQualificationTests '*vulkan*'` with RHI validation on and
  heaps off passed 8/8 five times (`vk-control-final1.xml` through
  `vk-control-final5.xml`). All 40 device traces kept timelines and
  the end-of-pipe fence enabled.
- `MetalSceneQualificationTests` with placement enabled passed 16/16
  with RHI validation on and 16/16 with it off (`vk-paired-final-on.xml`
  and `vk-paired-final-off.xml`).
- `VulkanQueueQualificationTests` filtered to admission, fence-only
  completion, synchronous readback and native aliasing passed 7/7
  (`vk-queue-final.xml`). The fallback case confirmed timelines off.
  Mixed physical queue waits still need a multi-queue host.

#### Standalone map memory comparison

2026-12-27, base `2c2e94097`, Apple M4, macOS arm64 Release. The
two maps showed **higher** in-flight device allocations in both heap
modes. Keep both options off by default. C8 placement works, but these
workloads do not meet the Stage 6 memory-benefit objective.

**Method.** UE 5.8.4 `FRHITransientAllocationStats` separates allocation
ranges from heap capacity and committed bytes. `MetalLLM::LogAllocTexture`
tracks native texture size. Durin measured the device total directly and
kept heap and logical RDG observations separate. Summing resource sizes
would count overlapping ranges repeatedly.

- Use the Stage 4 double-map Cook, Sandbox player start and
  `MacOS-arm64-Release-DurinGame`. Run `./DevTool run` with
  `--project Sandbox/Sandbox.dproject`, `--cook-root` and
  `--exit-after-ticks=630`. Verify the committed map, threaded Metal,
  2560×1440 output, two drawables, frame pacing and Water shading draws.
  Disable validation, Metal debug and RHI diagnostics for memory runs.
- Rotate `DURIN_METAL_HEAPS=off`, `pool` and `placement` across three
  rounds with a fresh process per map and mode. Only placement enables
  `bEnableTransientAliasing` in the scene graph. Retain ordinary renderer
  descriptor pooling in every mode. Do not drain the GPU between frames.
- Reuse the [standalone sampler](#standalone-water-memory) with 1 ms
  sleeps, present and completion reads. Include startup through present
  630 for the total. For play, count reads wholly inside a GPU span
  between presents 30 and 630. Sample arena capacity and high water
  separately. These are allocated bytes on unified memory, not physical
  residency. Short peaks can escape sampling. This comparison did not
  require an idle desktop or requalify timing budgets.

**Results in MiB.** Total, heap capacity and heap live high water are
maxima across three launches. In-flight is the range of the three play
peaks. Delta compares the largest play peak to the same map with heaps
off. Heap live includes reserved placement ranges. Do not add heap
figures to the device totals.

| Sandbox map | Mode | Total | In-flight | Delta | Heap capacity | Heap live |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| GrayboxStage15 | off | 287.88 | 259.75 | 0 | — | — |
| GrayboxStage15 | pool | 320.34 | 264.09 | +4.34 | 16.00 | 11.65 |
| GrayboxStage15 | placement | 306.84 | 264.34–264.53 | +4.78 | 16.44 | 12.08 |
| WaterBodiesDemo | off | 339.05 | 310.84 | 0 | — | — |
| WaterBodiesDemo | pool | 340.72 | 312.52 | +1.67 | 16.00 | 14.35 |
| WaterBodiesDemo | placement | 326.91 | 312.77 | +1.92 | 16.25 | 14.60 |

Each process yielded 4,732–6,184 active GPU samples. Each play window
covered 600 scene graphs and 600 present submissions. One Water pool
run lacked the last display callback in that window. Water recorded
eight shading draws per graph. Startup varied between launches.
The lower Water placement total does not imply a play saving.
Water stayed within the Stage 0 device limits of 360 and 328 MiB.
The maximum graphics non-footprint charge for Water pool was 35.47 MiB,
close to its 40 MiB limit. Graybox windowed results have a different
scope from the 1920×1080 Release Editor baseline.

**Why the heaps grew.** Four 4 MiB automatic pages left 4.35 MiB
unused at peak live allocation in Graybox and 1.65 MiB in Water.
The automatic allocator counted 12 and 11 oversized requests respectively.
None of the 18 runs recorded a heap overflow or allocation failure.

Both placement workloads realized five of five handoffs per play graph,
18,000 in total. All were instance-culling buffers, sized 8, 20, 144,
8 and 8 bytes. Four roots used 16 KiB each at native heap granularity.
The 188 logical successor bytes are not savings. In separate 120-tick
traces, the ordinary descriptor pool already gave the same physical ID
to each predecessor and successor in graphs 31–120 on both maps.
Placement still retains roots until GPU completion. Its capacity above
the automatic pool ranged from 256 to 448 KiB across launches.

The traced steady graph had 12 texture requests in Graybox and 15 in Water.
Matching GBuffer and half-resolution AO targets had overlapping lifetimes.
Water background color and the two shading outputs touched pass 34
together. No identical texture descriptors had disjoint intervals.
The full-resolution R8 pair `Scene.AmbientOcclusion.Resolved` (26–28)
and `Water.Coverage` (33–34) differed only by `SourceCopy` in the
alias key. The compiler placed them in separate buckets before Metal admission.

**Isolated Water control.** In one extra launch per heap mode, temporarily
add `SourceCopy` to coverage. Leave the compiler, heap cap and lifetime
proof unchanged. Pool play peak stayed at 312.52 MiB. Placement shared
the R8 backing in all 600 play graphs, but hit five heap overflows
and two declined texture handoffs during startup. Heap capacity
peaked at 28.38 MiB. Total and in-flight allocations rose to 379.16
and 336.89 MiB, exceeding both Water device limits. Treat this as a
diagnostic run. It does not isolate all device allocations by resource.
Do not ship the flag change or relax descriptor compatibility.

**Output and decision.** Run the Stage 4 Release Editor reference checks
for `GrayboxSceneQualificationTests` and `WaterBodiesDemoSceneTests` with
RHI and Metal API validation on and threaded replay. Each of the three
original modes matched all 18 reference images exactly. These checks
use the fixed test cameras, separate from the windowed memory runs.
After removing the probes and control, Game rebuilt and the Editor
matched all 18 images again with heaps off. Local logs, temporary patches
and `metrics.csv` are under `Build/MetalS6/Maps/`.

Before another default-on trial, measure unique backing bytes already
reused by the ordinary pool, live placement roots per in-flight graph
and retained fallback allocations. Prefer ordinary reuse for small chains
with no incremental saving. Evaluate shared placement ranges and page
reclamation against that baseline before increasing the heap cap.

#### Shared heap ranges and in-flight retention

2026-12-27, base `7ff59b410` plus this change. UE 5.8.4
`MetalBuffer.cpp` suballocates aligned blocks, merges adjacent free
intervals and compacts idle heaps. `MetalLLM.cpp` attaches lifetime
handlers to native objects. Durin uses ordered weak range references
and native handle leases. Removing expired intervals coalesces the
gaps without a completion callback into a possibly destroyed pool.
Both heap types use one per-device cap. Trim empty pages under pressure
or after two idle scans. Preserve tracked hazards and exact descriptor
compatibility. See [Metal heap policy](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md#experimental-transient-aliasing).

A backend-only refusal still extended the five small culling lifetimes
and added four ordinary buffer allocations in each map. The final policy
publishes a 16 KiB optional minimum on Metal placement devices. RDG
excludes smaller buffers before computing handoffs, release passes or
recording boundaries. Explicit required placement remains available.
If an earlier serial graph still owns a returned root and no compatible
root is reusable, use ordinary storage for the new chain. Never replace
the prior completion proof. Async fallback still requires a terminal join.

**Checks.** With placement enabled, Release Editor passed 66 Metal
headless, 10 Renderer allocator, 303 render contract, 258 RHI command
list, 16 paired scene and one cooked scene preparation case with both
validation layers on. The new tests fill a shared page, hold a native
handle after releasing its wrapper, merge adjacent holes, switch heap
types under pressure, trim idle pages and place two texture handles at
the same nonzero aligned offset. A delayed serial graph forces fallback
until completion. Unpublished and failed work stays protected.

The scene test now warms pipelines without borrowing alias roots.
Inline and threaded Metal produced zero planned and physical handoffs
for the small buffers. Adding two disjoint 64 KiB upload targets produced
one planned and one actual handoff per graph. Vulkan retained 7/7 and
2/2 on the original graphs and 8/8 and 3/3 with the added targets.
Release Game passed 60 headless cases with RHI validation off. Metal
API Validation remained on. Both Release presets built `all`. Local
receipts are under `Build/MetalS6/Shared/`.

The three stock modes each matched all 18 Stage 4 image references
exactly under both validation layers. After removing the probes and
rebuilding, the default mode matched all 18 again.

**Standalone recheck.** Repeat the [same sampling method](#standalone-map-memory-comparison)
on M4 using the same Cook, player start and 2560×1440 window. The
final series (`final.csv`) covers nine stock launches and two isolated
Water controls. Each launch recorded 600 presented play frames. Run each
stock placement twice, repeat Water off, and run the other modes once.
Both placement readings agreed on each map. Values are device allocation
peaks inside GPU spans in MiB. Heap capacity includes idle ranges.

| Map | Independent | Pool | Placement | Prior placement max | New heap capacity | Live high water |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| GrayboxStage15 | 259.75 | 260.30 | 260.30 | 264.53 | 12.20 | 11.65 |
| WaterBodiesDemo | 310.84 | 311.69 | 311.69 | 312.77 | 15.17 | 14.35 |

The stock graphs now have zero alias handoffs and the same allocation
counts in pool and placement modes (33 Graybox, 37 Water). The preliminary
backend-only filter recorded 37 and 41. Its Water off run also reached
353.03 MiB with a 310.84 MiB median and 596 valid presentation timestamps
(`metrics.csv`). Both final independent repeats peaked at 310.84 MiB.
The transient spike remains unexplained. These runs did not requalify
Stage 0 timing or establish physical residency.

In the temporary `SourceCopy` Water control, 200/600 play graphs admitted
the full-resolution R8 handoff. The others used ordinary storage while
the previous root was pending. Capacity was 19.17 MiB with no overflow.
The in-flight peak fell from 336.89 to 315.69 MiB and the total from
379.16 to 329.83 MiB. This still cost 4 MiB over the matched pool control.
The control flag and probes were removed. Keep heap modes opt-in.

#### Ordered pool reuse

2026-12-27, base `7ae8bf5d9` plus this change. UE 5.8.4
`FRDGBuilder::IsTransient` selects a resource path before
`CollectAllocateTexture` sends work to the transient or pooled lists.
Durin decides for the entire proven chain before extending last uses.
RenderCore owns queue ordering and Renderer owns the
[ordinary pool decision](../Runtime/Rendering/Pipeline/RenderGraph.md#transient-backing-aliasing).
Matching serial buffer and texture keys use one ordinary object. For
different active clears, prefer ordinary objects once every key has an
idle match. Recheck on acquire. Retire redundant serial roots only
after successful GPU completion. Independent queues retain join proofs.

The first scene run still borrowed two 64 KiB upload targets in one
submission. Moving each return onto its upload list and stopping parallel
lookahead at ordered successors gave both targets one physical ID in
inline and threaded Metal. The 96-wide case fell from 303104 to 237568
active bytes. A separate pair of textures with different clears exercised
one native handoff. Stock scene probes recorded zero. The allocator test
covers signed zero, a mixed three-member chain, delayed completion, busy
fallback, stable ordinary IDs and one eviction after completion.

**Standalone control.** Repeat the [map method](#standalone-map-memory-comparison)
on the M4 at 2560×1440 using the same Cook. The temporary `SourceCopy`
flag aligns R8 storage. Resolved AO clears to one and Water coverage
clears to zero. The first graph shared one placement, the second fell
back, then ordinary objects 20 and 21 served all 600 measured graphs.
No handoff or additional placement was needed in that window.

| Matched Water, MiB | Whole launch peak | In-flight play peak | Play median | Play heap capacity peak |
| --- | ---: | ---: | ---: | ---: |
| Prior placement | 329.83 | 315.69 | 315.69 | 19.17 |
| Ordered reuse, original page scans | 343.89 | 315.69 | 311.69 | 19.17 |
| Ordered reuse, per-frame placement scans | 343.89 | 311.69 | 311.69 | 15.17 |
| Matched ordinary pool | 339.89 | 311.69 | 311.69 | 15.17 |

The retired root left an empty page until approximately frame 57 under
the old scan cadence. Checking CPU placement leases each end frame
released it by presentation 9. Two empty scans are still required outside
pressure. Automatic heaps retain the 30-frame query interval. Startup
capacity still reached 19.17 MiB and device allocations peaked 4 MiB
above the matched pool. Launch peaks vary across runs. These are device
allocation observations. Residency and timing remain unqualified.

Stock placement remained at 260.30 MiB for Graybox and 311.69 MiB for
Water with no handoffs before the placement-only scan adjustment. Both
maps had zero placement pages to trim. The control reached pool parity
without a net memory saving. Keep both modes opt-in and Stage 6 open.
All 18 Stage 4 references matched exactly for each of off, pool and
placement. After removing the temporary flags and probes, the default
build matched all 18 again. Release Editor and Game built `all`.
Editor passed 654 cases across six targets with placement and both
validation layers enabled, four paired fallback cases with Metal heaps
off and seven focused MoltenVK queue and alias cases. Game passed
60 Metal headless cases with API Validation on and RHI validation off.

The next measurement should isolate startup overlap between the first
placement and the ordinary fallback. Local receipts and probes are in
`Build/MetalS6/Unified/`, including `Initial/` for the original cadence.

### Stage 7: Measure scheduling and close parity

Requires Stages 4–6. Outcome is a justified shipping policy per device class.

[Metal architecture Stage 7A](Archive/2026-12/MetalRHIArchitectureAlignment.md#stage-7a-evidence)
shares compute and blit encoders within a command buffer and retains full
binding submission. [Paired Release measurements](Archive/2026-12/MetalRHIArchitectureAlignment.md#stage-7a-release-comparison)
confirmed lower CPU encoding cost for independent compute writes and mixed
readbacks. Neither policy showed a repeatable cooked scene benefit.
[Stage 7B diagnostics](Archive/2026-12/MetalRHIArchitectureAlignment.md#stage-7b-release-comparison)
found similar reuse trends with replay ownership and more CPU work in
the completion callback. Browser contention prevents timing acceptance. Queue
scheduling and device-class qualification remain open here.

- [ ] Compare direct-queue batching and parallel recording first. Prototype a
  second queue only for measured independent work. Require GPU overlap traces,
  explicit signal/wait ownership, no circular waits, correct resource handoffs,
  shutdown and fallback. Evaluate split transitions only for a demonstrated
  dependency benefit. Preserve single-queue operation on every device.
- [ ] Compare variants on the same device and workload using the
  [performance baseline](../Development/Build/RenderingPerformanceBaseline.md).
  Report CPU and GPU frame distributions, stalls, transient peak bytes and
  first-use pipeline cost. Keep a measured single-queue decision if overlap
  fails the predeclared budgets. Do not infer API speed from different GPUs.
- [ ] Close every required matrix cell on final relevant inputs. Record
  conditional decisions and remaining exclusions explicitly. Publish lasting
  contracts in the owning RHI, shader, RDG and feature documents, remove
  superseded restrictions and reconcile the linked plans' evidence.

## Evidence and handoff

Follow [build](../Agents/BuildAndRun.md), [testing](../Agents/Testing.md) and
[GPU qualification](../Development/Build/NativeTestQualification.md) rules.
Select tests by changed behavior. Native Mac Editor exercises presentation
and plugins. Game tests cooked identities and runtime-only dependencies.
Win64 Vulkan protects shared API and renderer migrations. Use optimized builds
for performance decisions and validation-disabled behavior. Keep raw captures,
test receipts and timing samples under ignored `Build/` or retained CI storage.

For every gate record revision, relevant changes, target and case, host and
GPU, preset, execution and validation modes, fixture settings, expected and
observed results, artifact location and unresolved blockers. Reuse evidence
only while those inputs remain applicable. Track failures and unavailable
hosts separately. Completion requires all mandatory gates and documented
fallback evidence for each conditional path.

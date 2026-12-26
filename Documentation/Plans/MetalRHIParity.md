# Metal RHI Parity Plan

Summary: Qualify Durin's shared rendering workloads on native macOS Metal and Vulkan, migrate restrictive RHI contracts, and measure Metal memory and scheduling improvements.

Last reviewed: 2026-12-26

Status: Active
Completed:

## Current Status

Stage 0 is in progress. The [first baseline](#stage-0-evidence) covers C1,
the C2 shadow and Water descriptors, and C9 map dependencies and shared scene
checks. The [C3–C8 audit](#c3c8-baseline) covers current view, binding,
attachment, queue and allocation boundaries. The [Water captures](#water-rendering-baseline)
matched across Metal and MoltenVK in the Debug Editor baseline. The
[far-origin fix](#far-origin-water-detail) restores coverage and normal phase
in cooked Metal Game. [Release shader measurements](#metal-reassociation-cost)
support keeping the current policy pending a quiet full-frame comparison.
Next finish the workload matrix. Native Win64 Vulkan, standalone presentation
and authoritative performance and memory budgets remain open.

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
Apple Silicon Metal and native Win64 Vulkan independently. MoltenVK is an
additional same-host comparison with its own limits.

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
| C1 RHI creation | [Capabilities](../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#texture-validity-and-support) previously described null on unsupported creation. Both backends terminate and [creation Stage 5](RHICreationContractTightening.md#stage-5-align-ue-creation-semantics) requires ordinary allocations to succeed. Late discovery crashed Water. | S0 corrected the contract. S1 audit feature admission. Query optional paths before allocation. Distinguish descriptor errors, required allocation failure, alias eligibility before creation and accepted PSO compilation failure. |
| C2 Device limits | `MetalDynamicRHI.cpp` publishes 2D and cube, 8192 2D and six layers, while exact admission allows some arrays, volumes and larger sizes. A dimension bit cannot specify filterability, blending or shader writes. | S1 define guaranteed limits versus exact combinations. Replace unrelated constants with device facts or justified conservative bounds. Keep ES3_1 independent of optional features. |
| C3 Views and volumes | `RHI/Private/RHIResources.cpp` limits storage views to one color mip of 2D or 3D. Volume creation excludes render, resolve, depth and CPU readback. Metal admits selected 2D storage and RGBA16_FLOAT cube storage at creation and rejects cube-array shader views. Check view admission separately. | S2 implement legal volume and array paths first. Extend shared range, validation, hazard and reflection semantics together for array UAVs. Keep unsupported volume usages explicit until a named consumer and both backend tests justify changing them. |
| C4 Typed buffers | [Resource views](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md) and `MetalTexture.h` exclude formatted bindings. Native view creation alone cannot bind a shader or follow buffer renaming. | S2 migrate reflection, binding plans, alignment checks, backing retention and cooked compatibility together. Preserve structured and raw semantics. |
| C5 Depth and samples | `MetalPipeline.cpp` accepts D32, default multisampling, fill, unit lines and no stencil or depth clamp. `MetalCommandContext.cpp` and texture admission also constrain attachments. RHI already models D24S8, D32S8 and sample masks. | S3 enable complete paths behind actual support. Preserve exact D24S8 identity. Choose D32S8 at feature selection when appropriate. Never reinterpret bytes or silently downgrade samples. |
| C6 PSO identity | Vulkan and Metal separately compare canonical targets and sample counts. Full layout equality previously confused cascade Load with Clear. | S3 centralize the portable comparison in RHI. Retain format, active targets, resolve presence, read-only depth and sample compatibility. Keep load/store operations in the pass. |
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

- [RHI Resource Views](RHIResourceViews.md) owns view hierarchy and backing
  migration. Metal Stages 2 and 5 passed. Preserve the qualified backing
  lifetime when extending C3/C4.
- [RHI Creation Contract Tightening](RHICreationContractTightening.md) closed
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
- [ ] Complete the C1–C9 matrix for each workload. Define formats, usages,
  shader inputs and first failing operation. Classify each cell as required,
  device-dependent with fallback, explicitly unsupported, or unverified.
  Name the evidence for each.
- [ ] Pin device, OS, SDK, driver, shader profile, backend, validation mode,
  replay mode, asset revision, camera, resolution, time and image tolerances.
  Set numerical performance and memory budgets from repeated baseline runs
  before tuning. Record the rationale for any device-dependent exclusion.
- [ ] Establish the baseline using MetalRHIHeadlessTests, MetalBindingPlanTests,
  MetalSceneQualificationTests and matching native Win64 Vulkan cases. Record
  failures separately from unavailable hardware and check actual map and plugin
  selection in the rendered workloads.
- [ ] Exit when each required cell has an owner, a reproducer, a comparison
  oracle and an acceptance threshold. Carry unresolved platform access as a
  visible gate. Freeze independent rows even if another owner is blocked.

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

Metal publishes 2D 8192, cube 16384, six layers and one sample. Its current
predicate allows up to 16384 for 2D, 2048 per volume axis and 2048 2D array
layers for selected usages. These are code ceilings pending device probing.
`DirectionalShadowRenderer.cpp` sizes the atlas from the snapshot.
`SingleLayerWaterRendering.cpp` requests single-mip sampled color targets
for RGBA16_FLOAT background, normal/roughness and F0, R8_UNORM coverage and
R32_FLOAT device depth. `WaterSnapshotFragmentMain` writes depth to target 1.
`SampleWaterBackground` uses explicit texel loads. Stage 1 must distinguish
that requirement from hardware filtering.

**C9 fixtures.** The synthetic scene in `SceneRenderQualification.h` starts
at 96×64 SRGBA8_UNORM, eye (0, 0, 2500), forward normalized (1, 0, 0.1),
60° perspective. Preserve its resize, world shift and fallback cases.
The cooked Water reference uses 257×257, zero origins, half-width 257/9,
0.75 s, forced LOD0 and automatic LOD. Require one nearest-depth and one
shading pass when wet, zero shading passes after zone removal, changed wet
versus dry probe colors and the existing normal thresholds at 0.25 and 1.5 s.
Cross-device image tolerances, repeated optimized time and memory budgets
and the remaining workload settings are still unmeasured.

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
byte-identical in both modes. Standalone presentation is a separate gate.

`Build/WaterFar-regression.xml` passed both Metal Water targets, material
cook, Metal scene, shader qualification and Metal shader cook. Its one failure
was a rejected cached library reported as a generic miss. After retaining
the validator diagnostic for cache-only requests, `Build/WaterFar-cache.xml`
passed RenderShaderBuilderTests, DerivedDataBuildTests, ShaderBuildQualificationTests
and MetalShaderCookIntegrationTests. `Build/WaterFar-vulkan.xml` passed both
MoltenVK Water targets.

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
| Arrays and volumes, unsupported combinations | `StorageMipDistinguishesVolumeDepthFromArrayLayers` admits one volume mip or a 2D slice and rejects a layered UAV. Metal rejects 3D and 2D-array storage and sampled cube arrays at the texture query. `ArrayLayersCopyAcrossCubeBoundary` covers transfers only. Vulkan rejects cube arrays and has a separate `PublicTexture3DSamplingAndStorageWrites` gate. Keep second-cube shader writes and neighbor checks open for Stage 2. |

**C4 — Formatted buffers.** No required renderer use of a typed texel buffer
was found in the reference workloads. The explicit Vulkan fixtures provide
the comparison. Preserve structured and raw consumers during Stage 2.

- RHI and RDG preserve format, role and numeric class. For both SRV and UAV,
  `FormattedRangesUseTexelSizeForBothRoles` resolves six RGBA16_FLOAT texels
  at byte 16 to 48 bytes in a 64-byte parent. Misalignment, overrun and a
  four-byte stride fail. `TexelBindingsRequireMatchingRoleAndNumericClass`,
  `TexelBindingsPreserveFormatAndRejectUnformattedViews` and
  `ShaderViewRolesSurviveBothPayloadsAndRejectLegacyStorage` passed.
- Metal is explicitly unsupported. `SlangShaderCompiler.cpp` rejects each
  reflected texel role before MSL translation. `MetalRejectsEachTexelBufferRoleBeforeTranslation`
  identifies the offending input or output. `BuildMetalBindingMap` also
  refuses both roles, so `PrepareMetalBindings` cannot provide a valid plan.
  Direct R32_UINT creation reaches the terminal guard in `TMetalShaderView`
  even after logical validation succeeds (`RejectsUnsupportedShaderViews`).
- Vulkan checks format features, offset alignment and element limits in
  `VulkanTexture.cpp`. `FVulkanBuffer::UpdateView` replaces the native view
  and its ID after renaming. Retain the [compute and graphics discard cases](RHIResourceViews.md#vulkan-extension-qualification-at-4879b634b)
  as historical references. Metal needs equivalent readback and lifetime
  evidence before enabling either role or publishing new cooked artifacts.

**C5–C8 — Graphics and execution.** These paths reuse the shader bindings
above. Queue and memory policies have no separate shader permutation.

| Owner and classification | First boundary and acceptance |
| --- | --- |
| C5 MetalRHI, required D32 and picking | `D32DepthRejectsFarDraw` preserved green and depth 0.25 at all 8×8 pixels. `AuthoredHitProxyIdsMatchVulkanThroughProductionRHI` matched RG32_UINT bytes across both Mac backends and replay modes, including zero outside the 2×2 scissor. |
| C5 MetalRHI, unsupported | `RejectsUnsupportedShaderViews` verifies structurally valid D24S8, D32S8 and 2×/4× RGBA8 targets fail exact admission. Vulkan maps distinct depth formats. Metal pass encoding rejects resolves. `MetalPipeline.cpp` rejects stencil, non-default multisampling, non-fill modes, depth clamp and non-unit lines. Raster alternatives remain unverified on hardware. |
| C6 RHI, required | `PipelineTargetsIgnorePassActionsButKeepDepthAccessAndResolve` and `GraphicsPipelineKeyCanonicalizesInactiveState` verify equal keys across pass actions and separation by depth access, resolve, format and sample count. `DepthArrayLayersDrawIndependently` binds a Load pipeline in Clear passes and reads 0.125 on all three layers. Validation calls `IsCompatibleWithPass`. Vulkan and Metal still duplicate the canonical target plus raster sample comparison, also used at Metal bind. |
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

- [ ] Split device probing and format policy out of `MetalDynamicRHI.cpp`.
  Consolidate `ToMetalPixelFormat`, `IsMetalColorRenderFormat`, attachment
  checks and descriptor creation around the profile. Include dimensions,
  usage intersections, sample sets, filtering, blending, storage access, BC
  support, view compatibility, row alignment and stage binding limits.
- [ ] Keep structural validation in RHI. Derive conservative published masks
  and exact query results from the same facts. Provide portable queries only
  for decisions a caller cannot make through existing APIs. Check feature
  fallbacks before RDG compilation. Report logical name, normalized descriptor,
  rejected requirement and selected device on failure.
- [ ] Exit on boundary tables covering valid, invalid and valid-but-unsupported
  cases. Exercise each admitted representative on hardware. Verify no native
  allocation on query, no silent format conversion, and expected behavior
  under validation on and off. Include R32 float renderable versus filterable,
  D32 arrays, RGBA16 float cubes and unsupported storage combinations.

### Stage 2: Complete texture views and typed bindings

Requires Stage 1 and the relevant view migration. Outcome is consistent data
through allocation, binding, execution, copies, readback and retirement.

- [ ] Cover 2D arrays, cube arrays, 3D sampled and storage mips, individual
  faces, BC tails and pitched copies. Separate array elements, face slices
  and volume depth in descriptor resolution. Extend the shared storage range
  contract for layered writes with matching RDG subresource tracking.
- [ ] Lower typed SRVs and UAVs through native buffer-backed textures when
  admitted. Check offset, stride, range, format and device alignment. Carry
  access and slot identity through reflection, generated MSL, MetalBindingPlan,
  replay, resource renaming and cooked loading. Reject incompatible artifacts
  before publication. Test disabled-device fallback explicitly.
- [ ] Exit on exact integer and byte round trips, tolerance-bound float results,
  first and last slices of the second cube, untouched neighbor sentinels,
  nonzero mip and offset, replacement during deferred replay and cancellation.
  Run MetalShaderQualificationTests and affected shader Cook tests.

### Stage 3: Complete attachment and graphics state semantics

Requires Stage 1. Can proceed alongside Stage 2 for existing views. Outcome is
correct pass reuse and equivalent raster output.

- [ ] Move C6 comparison into one tested RHI operation used by both backend
  checks and Metal command binding. Distinguish pipeline identity from encoder
  state. Test Clear then Load reuse and deliberate format, access, resolve and
  sample mismatches.
- [ ] Implement selectable D32S8, independent depth and stencil actions, plane
  views, front/back operations, masks, references, clear and readback. Cover
  read-only transitions. Exercise supported 2x/4x and other advertised MSAA
  counts across texture creation, pipeline compilation, render pass resolve,
  store policy and sampling. Gate depth resolve separately from color resolve.
- [ ] Encode wireframe and depth clamp where supported. Verify reset after
  pipeline and encoder switches. Keep unsupported widths explicit. Reject
  unsupported combinations before native pipeline creation.
- [ ] Exit on depth occlusion, stencil masks, edge coverage, preserved cascade
  regions, resolve destination ranges and picking IDs in both replay modes.
  Verify cache reuse for compatible passes and separation for incompatible ones.

### Stage 4: Qualify shared scenes and cooked content

Requires Stages 2–3 for full acceptance. Stage 0 brought forward Water fixture extraction.
Outcome is a common correctness suite with independent native runners.

- [x] Reuse existing scene qualification helpers. Split platform setup out of
  WaterSurfaceRenderingVulkanTests, WaterZoneVulkanTests and the cooked demo
  fixture. Keep Vulkan-specific assertions in their native targets. Add Metal
  runners with the same scene, capture points and failure checks.
- [ ] Verify GrayboxStage15 shadows, picking, post processing, sky lighting,
  culling counts and fallback. For WaterBodiesDemo assert both water passes,
  sampled background depth and water color contribution. Compare ocean, lake,
  upstream and river mouth at 0.75 s and 2.5 s. Preserve the existing 1 mm
  height bound and river priority. Test zone removal and missing dependencies.
- [ ] Run MetalSkyLightingTests, MetalSceneQualificationTests,
  MetalShaderCookIntegrationTests and MetalCookedScenePreparationTests where
  applicable. Open both Editor maps through real presentation. Cook and launch
  standalone Game from the selected output without authoring dependencies.
- [ ] Exit on matching semantic probes and bounded image differences on both
  native hosts. Retain reference, actual and difference images on failure.
  A fallback map, missing pass, skipped case or runtime shader rebuild when
  prepared resources are required fails the gate.

### Stage 5: Make encoding and submission observable

Requires Stage 1 and the relevant transition and validation contracts. Land
diagnostics early enough to measure Stages 6–7.

- [ ] Carry RDG labels through command buffers and render, compute and blit
  encoders. Reopen active regions after encoder changes. Track timing validity,
  resource bytes, PSO creation, cache reuse, queue waits and completion latency.
  Preserve low-overhead disabled behavior and unsupported timestamp reporting.
- [ ] Exercise direct-queue FIFO, cross-list transitions, compute-to-graphics
  visibility, abandoned lists, delayed completion, repeated observation,
  device failure and shutdown. Keep CPU recording parallelism independent
  from GPU queue topology. No global idle wait in the normal render path.
- [ ] Exit with balanced native capture labels, no leaked queries or payloads,
  ordered readbacks and unchanged output under inline and threaded replay.
  Compare diagnostics off/on and validation off/on independently.

### Stage 6: Qualify private heaps and transient aliasing

Requires Stages 2 and 5. Outcome is safe reuse with a measured memory benefit.

- [ ] Separate upload, readback, dynamic and device-only allocation classes.
  Implement private heap pooling using native size, alignment, storage and
  hazard requirements. Measure residency, fragmentation and peak live bytes
  against independent allocations before permitting overlapping placements.
- [ ] Integrate RDG lifetime intervals through the experimental aliasing API.
  Prove last use happens before acquisition across all queues. Retain backing
  owners through GPU completion. Test whether overlapping placement satisfies
  C8. If it cannot, keep independent resources and record the required shared
  migration. Never use early `makeAliasable` as a lifetime shortcut.
- [ ] Exit on equivalent aliased and independent scene output, no reuse under
  delayed completion, correct cancellation and allocation-pressure fallback
  before alias creation. Verify no alias factory call on unsupported placement.
  Enable the optimization only after the Stage 0 memory and timing budgets
  pass. Record an unsupported result separately from a qualified implementation.

### Stage 7: Measure scheduling and close parity

Requires Stages 4–6. Outcome is a justified shipping policy per device class.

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

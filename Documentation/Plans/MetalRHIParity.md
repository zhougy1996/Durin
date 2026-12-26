# Metal RHI Parity Plan

Summary: Qualify Durin's shared rendering workloads on native macOS Metal and Vulkan, migrate restrictive RHI contracts, and measure Metal memory and scheduling improvements.

Last reviewed: 2026-12-26

Status: Active
Completed:

## Current Status

Stage 0 is next. Source baseline `5e6558a69`, Apple M4, macOS arm64 Debug Editor.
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
| C1 RHI creation | [Capabilities](../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#texture-validity-and-support) describes null on unsupported creation. Metal terminates and [creation Stage 5](RHICreationContractTightening.md#stage-5-align-ue-creation-semantics) requires ordinary allocations to succeed. Late discovery crashed Water. | S0–1 reconcile the stale text and tests. Query optional paths before allocation. Keep descriptor errors, required allocation failure, optional alias rejection and accepted PSO compilation failure distinct. |
| C2 Device limits | `MetalDynamicRHI.cpp` publishes 2D and cube, 8192 2D and six layers, while exact admission allows some arrays, volumes and larger sizes. A dimension bit cannot specify filterability, blending or shader writes. | S1 define guaranteed limits versus exact combinations. Replace unrelated constants with device facts or justified conservative bounds. Keep ES3_1 independent of optional features. |
| C3 Views and volumes | `RHI/Private/RHIResources.cpp` limits storage views to one color mip of 2D or 3D. Volume creation excludes render, resolve, depth and CPU readback. Metal further restricts storage to 2D and rejects cube-array shader views. | S2 implement legal volume and array paths first. Extend shared range, validation, hazard and reflection semantics together for array UAVs. Keep unsupported volume usages explicit until a named consumer and both backend tests justify changing them. |
| C4 Typed buffers | [Resource views](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md) and `MetalTexture.h` exclude formatted bindings. Native view creation alone cannot bind a shader or follow buffer renaming. | S2 migrate reflection, binding plans, alignment checks, backing retention and cooked compatibility together. Preserve structured and raw semantics. |
| C5 Depth and samples | `MetalPipeline.cpp` accepts D32, default multisampling, fill, unit lines and no stencil or depth clamp. `MetalCommandContext.cpp` and texture admission also constrain attachments. RHI already models D24S8, D32S8 and sample masks. | S3 enable complete paths behind actual support. Preserve exact D24S8 identity. Choose D32S8 at feature selection when appropriate. Never reinterpret bytes or silently downgrade samples. |
| C6 PSO identity | Vulkan and Metal separately compare canonical targets and sample counts. Full layout equality previously confused cascade Load with Clear. | S3 centralize the portable comparison in RHI. Retain format, active targets, resolve presence, read-only depth and sample compatibility. Keep load/store operations in the pass. |
| C7 Execution | [Compute](../Runtime/Rendering/RHI/SynchronousComputePipelines.md) requires an independent queue for physical AsyncCompute. Metal maps roles to queue zero. Vulkan synchronization2 is API-specific. | S5 preserve logical-to-physical mapping and explicit memory dependencies. S7 gate independent scheduling on actual queues. Never report Vulkan features to enable portable code. |
| C8 Memory | [Experimental aliasing](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md#experimental-transient-aliasing) assumes distinct resources sharing a retained backing. Metal buffers currently use shared storage. Relinquishing memory early can invalidate recorded users. | S6 separate CPU-visible storage and private heaps. Require a compatible placement and lifetime proof or revise the experimental interface with both backends before enabling aliasing. |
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
  migration. Reconcile its open Metal Stages 2 and 5 before extending C3/C4.
- [RHI Creation Contract Tightening](RHICreationContractTightening.md) owns
  failure classification and outstanding native failure evidence. Resolve C1
  there before changing production failure paths.
- [Native Test RHI Consolidation](Archive/2026-12/NativeTestRHIConsolidation.md) and
  [RHI Validation Architecture](RHIValidationArchitecture.md) own decorator
  coverage and ordered replay. Check their outstanding Metal gates before
  removing fixtures. [RHI Transition Architecture](Archive/2026-12/RHITransitionArchitecture.md)
  owns handoffs and cancellation. Respect its ordering with validation work.
- [Metal Cooked Libraries and Load Preparation](MetalCookedLibrariesAndLoadPreparation.md)
  owns metallib production, retention and preparation. Extend its existing
  identities and compare first-draw counters when changing shader inputs.

## Implementation Stages

### Stage 0: Freeze workloads and resolve contract conflicts

Start from the recorded revision. Outcome is a reviewed support matrix and a
reproducible failure inventory before changing shared behavior.

- [ ] Trace each C1–C9 row through public declaration, validation, backend,
  shader path, renderer consumer and test. Resolve conflicting creation text,
  define required formats and usages for each workload and record the first
  failing operation. Classify each cell as required, device-dependent with
  fallback, explicitly unsupported, or unverified. Name the evidence for each.
- [ ] Pin device, OS, SDK, driver, shader profile, backend, validation mode,
  replay mode, asset revision, camera, resolution, time and image tolerances.
  Set numerical performance and memory budgets from repeated baseline runs
  before tuning. Record the rationale for any device-dependent exclusion.
- [ ] Establish the baseline using MetalRHIHeadlessTests, MetalBindingPlanTests,
  MetalSceneQualificationTests and the matching Vulkan workload cases. Record
  failures separately from unavailable hardware. Confirm the intended map and
  plugin mounts, including a negative missing-plugin fixture.
- [ ] Exit when each required cell has an owner, a reproducer, a comparison
  oracle and an acceptance threshold. Carry unresolved platform access as a
  visible gate. Freeze independent rows even if another owner is blocked.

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

Requires Stages 2–3 for full acceptance. Start extracting fixtures after Stage 0.
Outcome is a common correctness suite with independent native runners.

- [ ] Reuse existing scene qualification helpers. Split platform setup out of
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
  delayed completion, correct cancellation and allocation-pressure fallback.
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

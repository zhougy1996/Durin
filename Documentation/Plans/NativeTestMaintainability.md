# Native Test Maintainability Plan

Summary: Preserve regression coverage while reducing duplicate setup, ambiguous ownership and mixed responsibilities in native tests.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

Audit complete at `ac7229b01`. Stages 0 through 2 complete. The original proposal
affects 42 declarations in 20 configured targets and retires zero cases.

Stages 3 and 4 retain rendering test organization and outcome review.
[Native Test RHI Consolidation](Archive/2026-12/NativeTestRHIConsolidation.md) owns validation
parity, device removal and movement of portable RHI assertions. Coordinate
shared fixture edits and reconcile selector changes across both plans.

The original checkout could not compile VerifyCasterUpdates. Prerequisite
`558a09955` retains proxy identity checks with the current pointer API.
On Win64-Debug-DurinEditor this baseline passed seven ordinary targets and
both static mesh qualification cases. ThumbnailVulkanTests failed only
TextureCubeThumbnailPreservesDirectionalPreview on reference colors.
Keep that baseline and tolerance unchanged during fixture work.

Stage 0 removed nine repeated observations. All 954 cases in the six targets
below passed on the same preset with identical discovered names relative to
`558a09955`. Local receipts are under `Build/NativeAudit` (Before and Stage0).

Stage 1 used `a65b340f9` plus the fixture changes on Win64-Debug-DurinEditor.
StaticMeshDrawWaitsForMaterialPublication used the same tetrahedron, so it
shares that builder too. All eight affected ordinary cases passed in isolated
processes and in their targets. The qualification target passed both cases
before and after. The diagnostic workload kept 64 primitives, 30 warm-up and
120 measured frames per run across three runs with identical peak container
storage (72,104 bytes). The four-primitive correctness path kept its own
update flush. Local samples are in `Build/NativeAudit/Stage1Samples.csv`.
No exclusive GPU timing comparison or performance claim is made.

The nine targets retained all 995 discovered names. Combining Stage 1 results
with unchanged Stage 0 targets gives 994 passes and the same cube preview
failure. All 15 actual and expected channel pairs matched the baseline
failure. The reference colors and tolerance remain unchanged.

Follow-up `b4438eed5` supplied the missing DisplayReferred vector in the cube
preview uniform and invalidated stale thumbnails. The original pixel test
passed alone and in all 25 ThumbnailVulkanTests on Win64-Debug-DurinEditor.
The first batch missed the cold wait in the separate material sphere case.
It passed unchanged on the whole-target rerun.

Stage 2 compared `b4438eed5` with the source split on Win64-Debug-DurinEditor.
RendererRDGAllocatorTests passed eight cases and RendererSceneContractTests
passed 165 before and after. Discovered names matched per target with no
duplicates across either set. Local reports and name inventories are in
`Build/NativeAudit/Stage2Before.*` and `Build/NativeAudit/Stage2After.*`.

### Evidence and limits

Reproduce the source census with Git-tracked files under `Engine/Tests/Native`
and `Sandbox/Tests/Native`. Count declarations once at their physical location,
including indented and multiline declarations. The 391 C++ files, three
Objective-C++ files and 117 headers total 280,609 physical lines. Of these,
354 files contain declarations. The remaining files include environments,
fixtures, helpers and a wrapper translation unit. Data, scripts, generated
sources and external test support are outside the declaration census.

| Declaration | Count |
| --- | ---: |
| TEST | 3,755 |
| TEST_F | 2,370 |
| TEST_P | 13 |
| DURIN_STATIC_MESH_COLLISION_ROUTINE_TEST | 13 |
| Total | 6,151 |

After refreshing `Win64-Debug-DurinEditor`, DevTool discovery agreed with the
registry on 137 ordinary, 22 qualification and three characterization targets.
The prior local list had 159 entries. Join compile command object paths to
registry names and account for the allocator wrapper below. This associates
6,042 declarations with 162 targets. Keep the 109 declarations in 20 other
translation units pending configuration-specific review, including Metal,
application hosts, game-only and optional tests. Conditional compilation and
parameter expansion can change executable counts. No test binaries were run.

The local CSV inventories under `Build/NativeAudit/` contain file, target and
declaration rows. A separate anchored macro count agreed per file. For triage,
count physical lines through the closing brace, compare whitespace-normalized
bodies, inspect repeated runs of eight substantive lines and adjacent identical
assertions, and count path appearances in the last 100 commits ending at the
audited revision. These heuristics select review candidates. They cannot prove
semantic equivalence. Detailed review covered selected examples only.

| Primary disposition | Declarations | Interpretation |
| --- | ---: | --- |
| Keep | 6,117 | Includes eight cases with nine redundant assertion candidates |
| Merge setup | 8 | Four pairs retain independent failures and state |
| Migrate | 26 | Eight allocator cases and 18 long scenario candidates |
| Delete whole case | 0 | No demonstrated equivalent replacement |

Twenty bodies of at least 400 lines account for 14,703 of 221,354 lines
within declarations. Two are outside this preset, in Metal headless and
cooked water demo coverage. The length threshold is a review aid only.
Material rendering, static mesh preparation, material proxy and directional
shadow files changed in 29, 22, 18 and 13 commits respectively. Package
changed in four despite its 12,460 lines. Prioritize repeated edits and
distinct failure modes over file size. Follow the separate
[execution investigation](../Investigations/NativeTestSelectionAndGranularity.md)
for timing and resource contention.

## Goal

Keep observable guarantees at their owning boundaries using the existing
[quality rules](../Development/Standards/CodeQuality.md#test-observable-behavior).
Preserve selectors, execution kinds, locks, platform coverage and diagnostics.
Use [native selection](../Agents/Testing.md) and the
[build workflow](../Agents/BuildAndRun.md) for each affected target. Compare
before and after inventories under matching configurations. Record missing
platform or hardware evidence explicitly.

### Coverage to retain

- Keep timer replacement, callback mutation, garbage collection, travel and
  streaming sequences in WorldTests. For the 384-line repeated placement case
  in WorldLifetimeTests.cpp, keep independent residency, missing-map recovery
  and gameplay transitions on the same timeline. Add phase context if touched.
- Preserve task cancellation, handle lifetime, serialization compatibility,
  collision golden bytes, corrupt inputs, failed-load cleanup and undo/redo.
  Keep the second request in ReflectionTypeTests.cpp around line 7394 because
  the single-read assertion tests memoization. Keep repeated cook runs,
  transaction operations and shutdown calls when they exercise state changes.
- Keep RDG validation, RHI command ordering and reflection failure tests.
  RDGTests.cpp has 219 declarations with a maximum span of 102 lines.
  Group by resource lifetime, scheduling and validation during related edits.
  Keep death-test boundaries and selectors. Apply the same approach to
  PackageTests.cpp by header, load failure and cook, and to ReflectionTypeTests.cpp
  by reflected type and serialization contract. Avoid mass file moves.
- Keep MaterialSceneVulkanTests proxy retirement and queued draw coverage,
  MaterialCompileLifecycleTests stale snapshot rejection and qualification
  checks. A CPU-only substitute would miss render-thread ownership failures.
- Keep both calls to `QualifySceneRenderRoutes(false, true)`, the only
  normalized body match, across Vulkan and Metal. Preserve the viewport header
  static assertion, isolation probes, startup characterization and Sandbox
  coverage. Verify host-specific behavior on its owning platform.
- Review direct compilation of production sources when changing dependencies.
  32 targets compile at least one file under `Engine/Source`, including 21
  files for ViewportTests and 13 for ContentBrowserWorkflowTests. Check symbol
  visibility and module initialization before changing linkage. No production
  API expansion or wholesale relinking is proposed.

## Implementation Stages

### Stage 0: Remove repeated observations

- [x] Recheck adjacent reads against the current source. Delete only the
  second assertion at each baseline line below after confirming no observable
  side effect. Keep the first assertion and each distinct postcondition.

| Target | File and second occurrence | Guarantee retained |
| --- | --- | --- |
| AssetPackageTests | PackageTests.cpp 7270, 8901, 11089 | Redirector flag, rejected graph and truncated load |
| ThumbnailTests | AssetThumbnailFixtureTests.cpp 48 | Cube platform data |
| EditorHostToolTests | LevelAssetEditorTests.cpp 1233 | Diagnostic after failed map open |
| EditorObjectTests | TransactionHistoryTests.cpp 1544 | Nested transaction identity |
| StaticMeshThumbnailTests | StaticMeshThumbnailRendererTests.cpp 534, 540 | Empty toolkit list after each separate shutdown |
| WorldTests | WorldSubsystemTests.cpp 1767 | Rejected actor publication during shutdown |

- [x] Run affected ordinary targets and compare case names. Retain the
  original invocation if a second call tests caching or idempotence.

### Stage 1: Share fixture construction

Independent of Stage 0 except for overlapping files. Pilot the first pair
before introducing any cross-target helper. Line numbers refer to the audit.

| File and declaration starts | Share | Keep local |
| --- | --- | --- |
| PackageTests.cpp 8291, 8423 | Scoped mount and detached payload construction | External threshold versus inline data, companion files and readback |
| StaticMeshThumbnailRendererTests.cpp 280, 345 | Fixture registration and mesh path | Warm hit versus corrupt entry, isolated cache roots and retry |
| ThumbnailVulkanTests.cpp 1945, 2051 | Tetrahedron geometry by value | Second section versus independent pools and submission order |
| StaticMeshRenderPreparationQualificationTests.cpp 36 and StaticMeshRenderPreparationVulkanTests.cpp 1673 | Mixed material inputs and mesh resource initialization | 64 versus four primitives, independent teardown, timing versus correctness |

- [x] Extract only shared setup with clear ownership. Keep assertions at
  callers and reset mutable state for each run. Drop an extraction if it
  needs behavior switches or obscures teardown.
- [x] Verify each pair alone and in its target, including warm and corrupt
  cache paths. Keep the qualification selection explicit and compare the
  measured workload with the original under the required timing conditions.

### Stage 2: Give allocator cases a direct owner

[RendererRDGAllocatorTests.cpp](../../Engine/Tests/Native/EngineTests/Private/RendererRDGAllocatorTests.cpp)
owns the allocation cases. It shares the accounting backend in
[RDGAllocationTestRHI.h](../../Engine/Tests/Native/EngineTests/Private/RDGAllocationTestRHI.h)
with [RendererSceneContractTests.cpp](../../Engine/Tests/Native/EngineTests/Private/RendererSceneContractTests.cpp).

- [x] Move the eight guarded allocator tests at lines 2277–2558 and their
  exclusive setup to the existing allocator source. Share only helpers used
  in both targets. Remove the implementation-file include and selector guards.
- [x] Verify RendererRDGAllocatorTests and RendererSceneContractTests retain
  their respective name sets, including quarantine, eviction and peak-live
  byte checks. Check that no case registers twice or changes target.

### Stage 3: Separate rendering inputs, observations and checks

Coordinate overlapping edits with Stage 1 and active renderer work. Start
with [MaterialRenderingVulkanTests.cpp](../../Engine/Tests/Native/EngineTests/Private/MaterialRenderingVulkanTests.cpp)
at line 525. Keep one scenario lifetime. Separate scene creation, frame
capture and named checks for direct versus grouped draws, attachment values,
culling and updates. Preserve transitions such as removal and zero instances.
Use existing readback support. Pixel equality alone cannot verify reuse or
resource retirement.

- [ ] Demonstrate that a deliberately wrong expected attachment or grouping
  result identifies the failing mode and phase. Restore correct expectations
  and verify the original case and target in the same process model.
- [ ] Expand only where that pilot makes failures easier to isolate. Review
  every row below and record migration or a reason to keep the current case.
  Retain deterministic numeric references, workload sizes and timing windows.

| Source stem and declaration starts | Responsibility to isolate |
| --- | --- |
| MaterialRenderingVulkanTests 525, 1831, 3561 | Grouping, world snapshots, clear-coat references |
| StaticMeshRenderPreparationVulkanTests 592, 1740, 3312, 3804 | Section facts, multi-batch factories, hidden LOD publication, feature level |
| DirectionalShadowBaselineVulkanTests 643, 1652, 2531 | Motion, occlusion and contact-shadow checks within qualification |
| GBufferQualificationTests 445 | Attachment validation, memory accounting and timed sampling |
| SkyBoxVulkanTests 226 | Face, mip and HDR sample expectations as named rows |
| SceneImportVulkanTests 130 | Import and reload versus sRGB output |
| MaterialCookTests 31 and TextureCookTests 236 | Dependency publication versus deterministic source-free loading |
| VolumetricCloudVulkanTests 112 and VolumetricCloudQualificationTests 276 | Reload behavior versus frozen route measurements |
| VulkanResourceCreationTests 483 | Resource family checks on the same RHI thread |

- [ ] Verify affected ordinary and qualification targets separately according
  to their execution contracts. Keep qualification evidence retrievable.
  Defer a general scene format, new runners or image baselines until multiple
  scenarios demonstrate a shared need.

### Stage 4: Check the outcome

- [ ] Review the first subsequent material or mesh change for repeated setup
  edits across the pilot pair. Compare touched files and failure diagnostics
  with the baseline examples. Retain an extraction only where setup has one
  owner and failure reports still identify the input, mode and observation.
- [ ] Reconcile all affected selectors and guarantees against the starting
  revision. Require a named surviving check and evidence it catches the same
  regression before retiring any whole case. Record validation and remaining
  configuration gaps here. Transfer any durable new authoring guidance to
  [Native Test Authoring](../Development/Build/NativeTestAuthoring.md).

# UE Material Render Proxy and Uniform Cleanup Plan

Summary: Simplify material Uniform evaluation and publication, unify render proxy updates and retire redundant texture and diagnostic contracts.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

Stages 0 through 6 are complete. The completed
[sampler plan](UETextureSamplersAndMaterialUniformUpdates.md#stage-5-verify-ordered-draws-and-retire-obsolete-contracts)
provides the ordered draw baseline. Preserve the
[owner release ordering](../../UEMaterialProxyLifetimeCleanup.md#stage-3-verify-the-rendering-handoff).
Pointer, collector and object index work remains in that plan and does
not block this one.

Stage 0 audit at `6bb5dfbe4` found construction only in Engine and its
tests. Sandbox and RoadWeaver consume the runtime indirectly. Sorting
keeps a snapshot for byte comparison. Scene, HitProxy and mesh keys
use record identity. Depth classification needs CPU evaluation before GPU
publication. Retain immutable storage and record IDs. MaterialEditor reads
aggregate publications and misses. Per-proxy counts are test probes.

Default requests follow device and quality settings. Mesh scenes and
preview requests pin explicit configurations. Preserve both semantics.
Non-default recompile demand comes from active scenes and previews,
with pending preparation also relevant to reload. A temporary command
reference cannot establish either. At Stage 0, SkyLight and preview
checked for a handle on the game thread and clouds copied handles into
scene data. Stage 5 preserves these checks by publishing the handle
before render-thread initialization of its target.

Existing regression coverage at `27f87ad23` includes ordered sampler
changes followed by full refresh, missing-map drain and restoration in
MaterialRenderingVulkanTests, simultaneous associations in
MaterialCompileLifecycleTests and batched scene retirement in
MaterialRuntimeTests. Reuse those cases and rerun after implementation.

Stage 1 on `732a3457a` plus these changes moved the indexed writer to
`FUniformExpressionSet` immediately to avoid an interim construction API.
This also completes Stage 2's builder removal. The accepted layout comes
from shader compilation or the cooked map's comparison with a recompiled
layout. The writer checks field bounds, values and texture types, and
fills one immutable snapshot. Removed the raw input protocol, duplicate
layout and padding scans, content hash and symbolic setters.
Win64 Debug threaded Vulkan passed MaterialRuntimeTests,
MaterialEditingPersistenceTests, StaticMeshPreparationTests and
StaticMeshRenderPreparationVulkanTests (`Build/Uniform1.xml`).

Stage 2 on `001000c00` plus these changes uses one shared member table.
Each layout selects its fixed texture/sampler prefix. No extra cooked
fields are needed. Compact evaluated slots include dimension and fallback,
including sparse cube defaults. CPU validity and GPU readiness are queried
on the cache. Win64 Debug Vulkan passed the four threaded targets in
`Build/Uniform2.xml` and both inline render targets in
`Build/Uniform2Inline.xml`, including ordered draws, layout replacement,
late map recovery and retirement during deferred updates.

Stage 3 on `fcdaa9597` plus these changes submits structural resources
and values together. Full and sparse value changes share depth handling.
Texture recaching invalidates evaluated data only. The layout identity
of the logical GPU buffer survives CPU invalidation so a compatible
installation can retain it. Batch updates retire commands and occlusion
history once per scene before installing resources. Removed the draw-list
guard, separate parameter initialization commands and unused release
declaration on slot updates.

Win64 Debug Vulkan passed Editor all and 19 distinct threaded Editor
targets (`Build/Uniform3.xml` and `Build/Uniform3Extra.xml`). The latter
reran both targets with the added scene revision and compatible reinstall
checks. Both inline draw targets and the focused threaded main-view
occlusion case passed (`Uniform3Inline.xml`, `Uniform3Depth.xml`).
MaterialCookTests produced `Build/Uniform3Corpus` and both threaded Game
targets passed (`Uniform3Cook.xml`, `Uniform3Game.xml` under `Build/`).
MaterialQualificationTests was built only. No timing or Metal claims.

Stage 4 on `399e3519d` plus these changes uses one lazy proxy table.
The default follows the active configuration on lookup or publication.
Explicit requests stay pinned even when they initially match the default.
The last published configuration replaces both initialization flags.
Attached scenes and persistent viewport slots contribute compile demand
to the program owner, including inherited permutations. Retained commands
and view snapshots only preserve lifetime. Changed-source reload also
keeps pending requests. Full reload still checks prepared resources.

Win64 Debug Vulkan passed Editor all, 16 threaded Editor targets
including Sandbox and RoadWeaver (`Build/Uniform4.xml`), and inline
material draw, static mesh preparation and package reload
(`Build/Uniform4Inline.xml`). MaterialRuntimeTests passed again with GC
during a pinned preview quality switch (`Build/Uniform4GC.xml`).
MaterialCookTests produced `Build/Uniform4Corpus` for both passing
threaded Game targets (`Build/Uniform4Game.xml`). No Metal or timing claims.

Stage 5 on `d8e4b77b4` plus these changes replaces the three completion
tails with `PublishCompletions`. CPU notifications include headless builds.
Direct and compiled uploads collect successful 2D and cube replacements
for scoped material discovery. Request callbacks can release a replacement
before the batch ends. The batch never uploads it again.

Removed `UpdateResourceInternal`, `RefreshMaterialSamplers`,
`bTextureReferenceInitialized` and `TextureReferenceFence`. SkyLight,
cloud and preview consumers copy the stable handle without waiting.
Only ordered render work reads its target. Package reload retains its
upload wait for candidate allocation validation. The final `ResourceFence`
still protects texture storage after owner release in a GC batch.

Win64 Debug Vulkan passed Editor all and 19 threaded Editor targets
including Sandbox and RoadWeaver (`Build/Uniform5Final.xml`). Material
draws, Texture Cook and package reload also passed inline
(`Build/Uniform5Inline.xml`). Coverage includes failed and canceled
rebuilds, retry, release inside a completion callback, fallback before
replacement, rejected reload and incremental purge with reference
initialization blocked. Texture lifetime tests cover both RHI execution
modes and inline scheduler shutdown. MaterialCookTests produced
`Build/Uniform5Corpus` for both passing threaded Game targets
(`Build/Uniform5Game.xml`). No Metal or performance claims.

Stage 6 on `268c0f9c6` plus these changes removes both per-proxy
counters and getters, unused aggregate fields, the indexed-write probe
and the dynamic-parameter counter API. Qualification reads existing
instance revisions outside the timed loops. Tests check immutable record
reuse, actual bindings, reparenting, failure recovery and owner release.
One isolated texture batch compares the process publication delta with
the two effective users and checks that the overridden record survives.
Process totals remain for MaterialEditor, validation diagnostics, batch
deduplication and qualification. Searches across Engine, Sandbox and
RoadWeaver found no remaining uses of the retired entry points.

Win64 Debug Vulkan passed Editor all and 19 threaded targets
(`Build/Uniform6.xml`), including compilation, reload, static mesh and
scene contracts, thumbnails, preview, Sandbox and RoadWeaver. Material
draws, Texture Cook and package reload also passed inline
(`Build/Uniform6Inline.xml`). The two modes cover 2D and cube proxy
replacement, sampler edits, shared clamp, layout changes, release and GC.

MaterialCookTests generated `Build/Uniform6Corpus`. Both threaded Game
targets passed against it (`Build/Uniform6Game.xml`). The focused
`DynamicInstanceUpdateWorkloads` case passed for 1,000 and 10,000
instances (`Build/Uniform6Dynamic.xml`). Sandbox Editor exited normally
after three completed ticks with threaded Vulkan (`Build/Uniform6Smoke.log`
and `Build/.agent-state/logs/20261220-120114-023466-17616-DurinEditor.log`).
Metal was not tested on this Windows host. No performance comparison
was made.

## Goal

Keep one path from accepted material parameters to the Uniform used by
draws. The compiled expression set owns field layout and evaluation.
The proxy owns current parameter values and requests recaching. The cache
holds evaluated data and the logical Uniform buffer. Renderer supplies
typed fallback resources. RHI owns the physical versions seen by recorded
draws. Reuse the existing deferred queue and material update context.

Use these UE 5.8 references under `Engine/Source/Runtime/Engine` when
reviewing the corresponding changes.

- `Private/Materials/MaterialRenderProxy.cpp` lines 604–757 for filling,
  updating and invalidating Uniforms. Follow the ordinary texture path.
- `Public/Materials/MaterialInterface.h` line 725 and
  `Private/Materials/MaterialInstance.cpp` line 2143 for proxy access.
  Durin must still support simultaneous preview configurations.
- `Private/TextureCompiler.cpp` lines 598–620 and
  `Private/ObjectCacheContext.cpp` line 992 for scoped discovery and
  batched recaching. See `Private/Texture.cpp` line 1332 for final release.

| Change | Required work | Work to avoid |
| --- | --- | --- |
| Compatible scalar, vector or texture parameter | Write effective values and invalidate evaluated data | Reinstalling an unchanged program |
| Same asset publishes a resource or sampler | Recache affected proxies against the live resource | Rebinding the asset, recompiling or recreating the logical Uniform |
| Reload replaces the asset object | Refresh effective bindings, respecting instance overrides | Reading the old object after retirement |
| Program, layout or draw policy changes | Compare accepted state and update affected draw lists | Inferring a layout change from an empty evaluation cache |

Retain the logical Uniform for compatible layouts. Rebuild dependent
commands when program, pipeline or depth eligibility requires it. Preserve
occlusion correctness independently of Uniform compatibility. Do not add
another change descriptor, dependency registry, cache generation or
per-frame scan. Keep package formats and shader bindings stable.

## Implementation Stages

### Stage 0: Establish consumers and observable behavior

Start from the sampler baseline. Resolve these questions before removal.

- [x] Trace production and test users across Engine, Sandbox and RoadWeaver.
  Identify which CPU readers retain evaluated data after invalidation,
  including sorting, depth classification, HitProxy and scene keys.
  Record which need content, identity or ownership.
- [x] Trace default and explicit configuration requests through quality
  switches, preview, compilation and shader reload. Determine which
  handles must follow the active configuration and which stay pinned.
  Identify actual demand for non-default compilation before replacing
  reference-count checks.
- [x] Identify GT texture reference consumers and the first operation
  that needs a ready RHI reference. Record whether each can defer access.
  Inventory editor counters separately from test-only observations.
- [x] Reuse existing coverage and add missing behavior tests before
  removing probes. Include invalidation followed by a full value refresh
  before drawing, late shader availability and simultaneous configurations.

Exit with the consumer decisions and regression cases recorded here.
No production changes are required for this stage.

### Stage 1: Remove redundant representation construction contracts

Depends on Stage 0. Start in `MaterialRenderRepresentation.cpp` and
`MaterialRenderTypes.h`.

- [x] Delete material `ContentHash`, `GetContentHash()` and runtime hashing.
  Compare actual payload, resource pairs and fallbacks in tests. Keep
  `RecordId` while renderer identity consumers remain.
- [x] Migrate fixture construction to test support. Remove public
  `SetScalar`, `SetVector`, `SetVector2`, `SetVector4`, keyed `SetParameter`,
  `FindField`, `RejectField` and raw `TryCreate` once consumers migrate.
  Exercise the production indexed writer in fixtures.
- [x] Validate compiled layout at creation and load. Remove repeated
  layout validation, padding coverage allocation and whole-payload
  rescans from trusted evaluation. Preserve bounds, type, finite-value
  and texture dimension checks where untrusted values enter.
- [x] Eliminate the const `Build()` copy of payload, references and
  fallbacks. Do not introduce a second trusted builder API.

Exit when malformed input still fails at its boundary, persistence and
sorting tests compare real data, and normal evaluation performs one write
per bound field without a content hash or a second layout validation.

### Stage 2: Fill and publish Uniforms from the compiled expression set

Depends on Stage 1. Finish removing the builder before changing proxy dispatch.

- [x] Move indexed filling into `FUniformExpressionSet`. Delete
  `FMaterialRenderRepresentationBuilder`, its input envelope and the
  independent build and validation protocol. Keep only the evaluated
  storage required by Stage 0 readers. Preserve immutable snapshots
  where a reader can outlive a cache update.
- [x] Derive fixed texture and sampler member descriptions once from
  the accepted layout. Remove the per-publication `Members` construction
  and full field scan in `FSurfaceMaterialResources::Publish`. Resolve
  asset and shared samplers once. Keep typed fallback selection with
  the renderer and one call to update the logical Uniform.
- [x] Centralize CPU validity and GPU publication checks in
  `FUniformExpressionCache`. Keep CPU-only classification possible.
  Preserve deferred publication outside render passes, late map recovery
  and cancellation on release. Queue membership alone cannot represent
  prior demand after draining.

Exit when CPU readers, fallback draws and retained commands agree on the
same evaluated values. Verify old and new pixels, both resource entries,
logical Uniform identity and a layout-change control in both Vulkan modes.

### Stage 3: Separate program installation from value updates

Depends on Stage 2. Apply the change table to `MaterialInterface.cpp`,
`MaterialProgramPreparation.cpp` and `MaterialRenderProxy.cpp`.

- [x] Give structural installation, value writes and texture recaching
  distinct call sites. Remove empty parameter spans as a signal to
  reinstall a program. Explicitly handle missing or rejected programs.
  Keep indexed writes for sparse updates and full refresh for rebinding.
- [x] Internalize GT and RT setters used only inside the proxy. Merge
  duplicate depth and occlusion decisions for full and indexed writes.
  Retire borrowed bindings even if the proxy is never drawn again.
- [x] Keep batch scene discovery on RT in `FMaterialUpdateContext`.
  Separate scene notification from proxy mutation and count submissions
  at the submission boundary. Delete `bDrawListsAlreadyUpdated` and its
  guard. A batch must not force a policy change or notify a scene twice.

Exit when compatible edits preserve command slot and primitive revision,
depth eligibility changes still rebuild affected commands, and scene
detachment during a queued batch is safe.

### Stage 4: Unify default and configured proxy management

Depends on Stage 3 and the configuration decisions from Stage 0.

- [x] Use one initialization, publication, recache and release path for
  default and configured proxies. Replace the parallel
  `bMaterialProxyPublicationDirty` and `Entry.bInitialized` protocols.
  Cover pre-start edits, GC owner refresh and inactive backends.
- [x] Share proxy identity only for equivalent lifetime and configuration
  semantics. Keep pinned previews stable across a default quality change.
  Do not force all configurations into a single mutable instance.
- [x] Remove `HasReferencedRenderProxy` and `GetRefCount() > 1` as
  compilation and reload policy. Use the demand identified in Stage 0.
  Retain counted ownership, queued command safety and `bOwnerReleased`.

Exit when temporary command references cannot change compilation choices,
unused configurations stay cold and active previews survive reload and GC.

### Stage 5: Consolidate texture completion and reference readiness

Depends on Stage 4. Limit texture work to the Uniform handoff.

- [x] Combine the three completion tails in `Texture2DCompilation.cpp`.
  Preserve completion notifications independently of GPU availability.
  Route successful resource updates through one recache decision for
  direct and batch publication. Remove the caller obligation to pair
  `UpdateResourceInternal` with `RefreshMaterialSamplers`.
- [x] Keep scoped discovery and deduplicate affected materials per batch.
  Failed and canceled rebuilds retain the previous resource. Verify retry,
  rejected package reload and explicit release followed by replacement.
- [x] Migrate SkyLight, cloud and preview consumers where command order
  provides readiness. Remove `TextureReferenceFence` only after the last
  synchronous reader migrates. Consolidate mirrored initialization state
  with `FTextureReference` where safe. Record any remaining wait and reader.
  Preserve the final `ResourceFence` and GC batch release ordering.

Exit when sampling stops between explicit release and rebinding or
replacement, and pending initialization, incremental GC and shutdown
cannot expose a retired texture.

### Stage 6: Retire test protocols and verify the final path

Depends on Stages 1–5. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows and reuse applicable evidence.

- [x] Replace assertions about setter counts with binding, draw and
  lifecycle checks. Delete per-proxy publication and resolution counters
  and getters once migrated. Keep editor diagnostics and focused evidence
  of batch deduplication. Search all projects for obsolete entry points.
- [x] Cover material runtime, compile lifecycle, shader reload, static mesh
  preparation, renderer scene contracts, thumbnails and editor preview.
  Validate affected Sandbox and RoadWeaver consumers. Use an Editor all
  build if shared header changes prevent bounded consumer coverage.
- [x] Run ordered material draws, texture cook and package reload in inline
  and threaded Vulkan. Cover 2D and cube proxy replacement, sampler-only
  edits, shared clamp, layout change, GC and bounded startup and shutdown.
  Use a fresh material cook and Game draws to verify runtime layout
  reconstruction without editor validation. Record backend gaps.
- [x] Update [Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md),
  [Texture System](../../../Runtime/Assets/Families/TextureSystem.md) and
  [Render Resource Lifecycle](../../../Runtime/Rendering/Pipeline/RenderResourceLifecycle.md).
  Record tested revision, inputs, reports, deletions and justified
  exceptions in Current Status. Claim performance gains only with samples.

Exit with one production evaluation and publication path, no compatibility
wrappers for retired APIs and passing evidence for the final relevant inputs.

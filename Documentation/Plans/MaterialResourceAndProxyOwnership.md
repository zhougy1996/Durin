# Material Resource, Proxy and Parameter Inheritance Plan

Summary: Give each shader permutation one resource per configuration, each material interface one stable render proxy, and each instance local parameter overrides resolved during uniform evaluation.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

The revised Stage 3 selects one global material quality for rendering.
Simultaneous quality previews required separate binding identities and
demand migration across scenes. Keep quality selection in compilation
and Cook, and select render state by feature level on each proxy.

The original stages passed on Win64. Native macOS execution remains
required before closure. Earlier results predate the revisions to Stages 1,
3 and 4 and the Stage 5 changes to shader delivery and structural edits. These
changes still need native qualification.

The Stage 4 revision removes per-key publication and depth comparisons
on each parameter write. Each writer publishes its local values together
so descendants only need invalidation. This trades more copying on sparse
edits for one publication path. Structural updates withdraw borrowed draws.
Deferred evaluation handles failure and recovery before mesh caching.
The earlier evaluation counts are historical measurements. See
[material publication](../Runtime/Rendering/Materials/MaterialSystem.md#renderer-boundary).
Builds and native tests are deferred for this revision.

This plan replaces Material Editing and Shader Production Boundary. Its
last document revision is `78405799e` at
`Documentation/Plans/MaterialEditingAndShaderProductionBoundary.md` in Git.
That revision records Stages 1–5 and Win64 Stage 6 evidence, including the
audit and separate cooked replay. The native macOS gate remains open in
Stage 5 below. Preserve the implemented Editor/Game split throughout.

### Stage 5 evidence

Tested the Stage 5 working tree based on `5331ed66d` on Win64 with MSVC
x64. The Stage 5 commit identifies the tested source changes. No serialized
data, uniform program or shader format changed.

- Static review covered Engine, plugins and Sandbox source and tests.
  Sandbox has no direct material ownership calls. Removed resource root,
  instance and ID accessors and the duplicate graph parent walk. Editor
  graph capture now uses the supplied owner. No per-quality proxy search
  remains. Binding enumeration still serves device release, publication,
  texture refresh and demand transfer.
- Post-process blending and binding selection now reject the same stale
  owner after named replacement. The first pass used an unpinned view's
  initial SM5 level and failed four scene cases. Restoring default scene
  selection for views without explicit quality fixed all four.
- Win64-Debug-DurinEditor passed all 22 targets in `Build/Stage5.xml`.
  MaterialCompileShutdownTests, AssetCompilingManagerTests, MaterialSceneTests,
  RendererSceneContractTests and Vulkan readbacks covered shutdown,
  replacement, retained snapshots, shared PSOs, fallback and recovery.
  Stage 4's two controlled runs still apply to the unchanged proxy creation,
  local writes and uniform evaluation paths. The two extra ancestor proxies
  on first use replace eight new proxies on the first quality switch.
  The two four-write batches dropped from 32 to 16 and 64 to 14 input
  resolutions respectively, including immediate depth checks. No wall-clock performance claim is made.
- MaterialCookTests exported a fresh `Build/Stage5FinalCook`. Separate
  Win64-Debug-DurinEditor and Win64-Debug-DurinGame processes replayed
  MaterialCookGameDrawTests with `DURIN_MATERIAL_GAME_CORPUS_DIR` pointing
  there. Coverage included nested texture, static and depth overrides,
  High and Low preparation, missing stages followed by library restoration
  and corrupt-stage rejection on demand. Game also passed
  MaterialGamePreparationTests. `Build/Stage5Replay.xml` and
  `Build/Stage5Game.xml` report one and two passing targets respectively.
  All three reports show zero failed, disabled or skipped targets.
- Both Win64 Debug presets built `all`. Editor built Sandbox,
  SandboxPluginBuild and DurinAssetTool. Debug and Release Game built
  SandboxGameReceipt. Shipping Game built `all`. MaterialBoundaryAudit
  verified six Editor images and 484 objects, then 23 images and 789
  objects in each Game preset. Both receipts passed with 25 products each.
  The binary and header checks found no Game shader production dependency.
  Release and Shipping were build and audit checks only.
- DocTool validated all five changed documents and the plan set including
  archives. No C++ or test input changed after the passing runs.

Native Metal tests were inspected only. This Windows host has no native
macOS runner. On an arm64 Mac at the Stage 5 revision, use a fresh output
directory shared by both processes and record the revision, any skips and
the library, PSO, lifetime and replay outcomes before closing the plan.

```sh
export DURIN_TYPED_GRAPHICS_COOK_DIR="$(mktemp -d)"
./DevTool test --preset MacOS-arm64-Debug-DurinEditor MetalShaderCookIntegrationTests MetalCookedScenePreparationTests MetalTypedGraphicsTests
./DevTool test --preset MacOS-arm64-Debug-DurinGame MetalTypedGraphicsTests
```

### Stage 4 evidence

Tested the Stage 4 working tree based on `f6477312d` with MSVC x64.
Win64-Debug-DurinEditor passed 17 targets in `Build/Stage4.xml`, including
MaterialRuntimeTests, MaterialResourceTests, MaterialSceneTests,
MaterialCollectionRenderQualificationTests, MaterialRenderingVulkanTests
and both package reload targets. The scene test compared CPU and render
results across a switch to an equal-layout program with a different input
name, then checked a retained snapshot after collecting the old parent.
Vulkan readbacks covered inherited vectors, scalar edits, an explicit empty
texture, shadowing and clearing back to an edited parent.

MaterialCookTests exported `Build/Stage4Cook`. Both Editor and
Win64-Debug-DurinGame passed MaterialCookGameDrawTests. Game passed
MaterialGamePreparationTests. See `Build/Stage4Replay.xml` and
`Build/Stage4Game.xml`. Both presets built `all` including Sandbox.

Two separate Editor processes repeated the Stage 0 probe with the same
graph, 128 children, eight scene references and no-op upload. Both gave
the following deltas. Inputs count successful resolutions during evaluation.
Ordinary writes send only source-local changes and dependent proxy addresses.
Temporary instrumentation was removed before qualification.

| Operation | Resources | Proxies | Inputs | Evaluations |
| --- | ---: | ---: | ---: | ---: |
| Bind High and drain | 1 | 10 | 8 | 8 |
| Four parent writes before drain | 0 | 0 | 8 | 8 |
| Drain after writes | 0 | 0 | 8 | 8 |
| Dynamic override and drain | 0 | 0 | 1 | 1 |
| Unbind High, bind Low and drain | 1 | 0 | 8 | 8 |
| Four parent writes and drain | 0 | 0 | 14 | 14 |
| Reload All and drain | 0 | 0 | 0 | 0 |

The first bind creates parameter-only proxies for both ancestors. Low
reuses all ten proxies. The first direct numeric edit checks opaque depth
immediately. Later edits coalesce until the drain. After switching quality,
only seven unshadowed Low bindings need these two evaluations each.
Detached High bindings and the other 120 children perform no evaluations.
Reload entered preparation twice as in Stage 0. The probe measures work counts only.

### Stage 3 evidence

Tested the Stage 3 working tree based on `8d1b799f4` with MSVC x64.
Both Win64-Debug-DurinEditor and Win64-Debug-DurinGame passed `all`,
including Sandbox. Engine, Water and test callers now borrow configuration
bindings for drawing. Only `GetRenderProxy()` returns proxy identity.

- `Build/Stage3.xml` reports 18 passing Editor targets including
  MaterialSceneTests, MaterialResourceTests, MaterialThumbnailTests,
  MaterialEditingSessionTests, RendererResourceReloadVulkanTests,
  MaterialRenderingVulkanTests, WaterZoneTests and DirectionalShadowBaselineVulkanTests.
  No targets failed or skipped.
- High and Low shared a proxy and retained separate maps and GPU uniform
  buffers in both access orders across material RHI release and republication.
  A failed Low view selected the Low default while High stayed drawable.
  Resolving the scene feature level before view material selection restored
  the Vulkan visualization and depth readbacks.
- A persistent default view switched quality while a pinned view stayed fixed.
  Demand followed a parent change and full shader reload without a scene
  reference on the owner. Immediate permutation gain needed demand transfer
  before scheduling. Closing the pinned view removed Low from subsequent
  explicit compilation. Reload checks the owner's counters directly.
- MaterialCookTests exported `Build/Stage3FinalCook` using
  `DURIN_MATERIAL_GAME_CORPUS_DIR`. Both presets passed MaterialCookGameDrawTests.
  Game also passed MaterialGamePreparationTests. See `Build/Stage3Replay.xml`
  and `Build/Stage3Game.xml`. No serialized format changed.

### Stage 2 evidence

Tested the Stage 2 working tree based on `d5d4f6fd9` with MSVC x64.
The Win64-Debug-DurinEditor and Win64-Debug-DurinGame `all` builds passed
including Sandbox. The material layout and virtual interface changed.
Asset serialization and shader formats are unchanged.

- Win64-Debug-DurinEditor passed the 16 targets in `Build/Stage2.xml`,
  including MaterialResourceTests, MaterialCompilerTests, MaterialCookTests,
  MaterialSceneTests, MaterialRenderingVulkanTests and RendererSceneContractTests.
  The scene test checked M/A/B resource identity at High and Low, a static
  switch on B, reset and reparenting during background compilation. A broken
  chain reported a local error and recovered on reparent. Canceling a child
  left the parent's pending work intact. Inherited edits still advance the
  content revision used by the editor without scheduling local work.
- The PSO manager retained both policies for siblings sharing a resource.
  The focused MeshPSOPrecacheQualificationTests case
  `ForwardDepthPoliciesShareShadersButSelectDifferentPipelines` passed
  in `Build/Stage2PSO.xml`. Each drawing interface retains its last
  compatible depth and sky policy.
- MaterialCookTests exported `Build/Stage2CookFinal` via
  `DURIN_MATERIAL_GAME_CORPUS_DIR`. Both presets replayed it through
  MaterialCookGameDrawTests. The depth-only instance shared the base
  resource and its blend override descendant selected a separate one.
  Game also passed MaterialGamePreparationTests. Reports are
  `Build/Stage2Replay.xml` and `Build/Stage2Game.xml`.

### Stage 1 evidence

Tested the Stage 1 working tree based on `be74acf41` with MSVC x64.
Win64 Debug Editor and Game `all` builds passed including Sandbox. Game
coverage here is compile and link only. The shared material virtual interface
and proxy layout changed. No serialized asset or shader format changed.

Win64 Debug Editor passed MaterialRenderingVulkanTests,
MeshPSOPrecacheQualificationTests, RendererSceneContractTests,
MaterialSceneTests, MaterialResourceTests, StaticMeshMaterialTests and
MaterialThumbnailTests. After strengthening map and policy assertions,
reran the two changed targets MaterialRenderingVulkanTests and
RendererSceneContractTests successfully. Other inputs were unchanged.
Reports `Build/Stage1.xml` and `Build/Stage1Draw.xml` show zero failed
or skipped targets. No performance comparison is claimed.

- Vulkan forward DeviceDepth readback observed the default surface at
  0.75 while the foreground had no map. With the shared map installed,
  disabled foreground writes exposed the 0.5 background on successive
  frames. Clearing and restoring the override produced 0.75 then 0.5.
- The PSO qualification exercised both depth orders on a single resource,
  checked the collected depth-stencil write flag and verified repeat hits.
  The manager fixture also checked policy capture from real parent and child
  interfaces sharing a map. Stage 2 moved request lifetime to the shared resource.
- The caller review found no remaining resource property getters in Engine
  or Sandbox. Shader-only lookups remain available.

### Stage 0 caller inventory

Searched Engine and Sandbox source and tests at `bff8e7afa` for resource,
property, proxy, fallback, cache and binding lookups, ownership containers
and pointer comparisons. No direct Sandbox consumers surfaced.

| Identity required | Migration sites and guarantee |
| --- | --- |
| Program and readiness | `MaterialProgramPreparation`, `MaterialCompileLifecycle`, `MaterialShaderReload`, `MaterialUpdateContext` and `MaterialGamePreparationTests` need configuration-specific status, diagnostics and lifetime. Preserve passive lookup and explicit preparation. |
| Program plus draw state | `PSOPrecacheMaterial.cpp` checks that the owner still selects the resource. Keep that stale-request check. Its key compares and hashes the resource pointer alongside preparation, factory and draw inputs. Add effective pipeline differences to equality and hashing before sharing resources. |
| Effective draw state | Mesh passes, shadows, hit proxies and PSO preparation need matching pass eligibility, raster and depth state. Thumbnail preparation checks readiness. |
| Retained binding | `MeshComponent`, `FMeshBatch` and `MeshPassProcessor` must carry the selected configuration through fallback, shader and uniform selection. `FScene::UpdateStaticDrawListsForMaterials` compares used proxy pointers and special-cases the default. Keep invalidation of affected retained commands and the lifetime of captured uniform ranges. |
| Per-view binding | Post-process nodes resolve weak material references at submission. The current proxy supplies the program and cache for the view feature level. |
| Instance and cache | `MaterialRenderProxy` keys deferred requests and reuse by pointer. Preserve per-binding dirty state, scene references and cancellation. `MaterialCookGameDrawTests`, `TextureCookTests` and `EditorTextureSmokeTests` consume configured bindings or evaluated resources. Keep value and lifetime checks. |

Retire depth-only resource identity, per-quality proxy identity and eager
descendant input copies. Preserve distinct values for independent instances,
including reusable post-process MIDs, and the replacement behavior checked by
`AssetCompilingManagerTests`. No test found required distinct depth-resource
addresses. The camera test now observes both selected qualities in live views
instead of comparing against a configured getter. Migrate the new scene tests'
draw and binding accessors in Stages 1 and 3 while keeping their outcomes.

### Stage 0 measurements and coverage

Win64 MSVC, `Win64-Debug-DurinEditor`, revision `bff8e7afa`. Two separate
filtered MaterialSceneTests processes returned identical deltas. Temporary
instrumentation and raw results are local to `Build/StageZero/probe.patch`
and `Build/StageZero/counts.txt`. No timing or pixel claim is implied.

Use FRenderSceneHarness at its default feature level. Feed one scalar R
directly to roughness on an opaque base. Attach one constant parent with
127 constant children and one dynamic child. Reset after creation. Simulate
visibility with scene references on the dynamic child and seven constants.
Compile synchronously per quality, acquire scene proxies and drain deferred
uniforms with a no-op upload callback. Flush render commands at each boundary.
Count new compilation resources, newly allocated asset proxies, successful
full or incremental proxy input resolutions, and numeric evaluations on
cache misses including immediate depth checks.

| Operation (in order) | Resources | Proxies | Inputs | Evaluations |
| --- | ---: | ---: | ---: | ---: |
| Bind High and drain | 1 | 8 | 8 | 8 |
| Parent R = 0.1, 0.2, 0.3, 0.4 before drain | 0 | 0 | 32 | 8 |
| Drain after writes | 0 | 0 | 0 | 8 |
| Dynamic R = 0.8 and drain | 0 | 0 | 1 | 1 |
| Unbind High, bind Low and drain | 1 | 8 | 16 | 16 |
| Parent R = 0.5, 0.6, 0.7, 0.8 and drain | 0 | 0 | 64 | 21 |
| Reload All with unchanged sources, finish compilation and drain | 0 | 0 | 0 | 0 |

Reload entered shader preparation twice. This measures the unchanged-map
path. After switching, both qualities still resolve inputs for eight children,
including the locally overridden leaf. The other 120 loaded children have
no proxies. Input counts exclude dependency discovery. Compare evaluation
counts separately because the second sequence includes a masked leaf.

MaterialRuntimeTests, MaterialResourceTests and StaticMeshMaterialTests
passed before instrumentation. After removing probes and rebuilding Engine,
all three plus MaterialSceneTests passed with the Stage 0 test changes
(`Build/StageZero/results.xml`, four targets, zero failed or skipped).
No pre-existing failure observed. The new preview check initially requested
SM5 above the harness capability and now uses the active feature level.
Scene coverage checks redundant and reversed depth, static switch gain and
reset, local scalar preservation, passive lookup, pending and failed fallback,
diagnostics, recovery on reparent and concurrent High/Low selection.

## Goal

Make resource selection, draw state and parameter inheritance independently
understandable. For a base M, depth-only child A and parameter-only grandchild
B, all three select M's resource for a given configuration. B draws with A's
depth policy and B's nearest parameter values. A static switch on B gives B
its own resource while B continues to inherit A's depth and parameters.
Resetting the switch restores sharing. No operation changes a sibling view.

### UE 5.8 reference and Durin decisions

Reference checked against UE 5.8.2 CL 56702186, under
`Engine/Source/Runtime/Engine/Private/Materials/MaterialInstance.cpp`.
Use symbols to locate the comparison on other installations.

| UE reference | Decision for Durin |
| --- | --- |
| `UMaterialInstance::GetMaterialResource`, `bHasStaticPermutationResource` | Follow one parent chain to the nearest shader owner. Keep Durin's classification of shader inputs so depth-only changes reuse the program. |
| `UMaterialInstance::GetRenderProxy`, `FMaterialInstanceRenderProxy::GetMaterialNoFallback` | Keep proxy identity stable. Select the feature level explicitly and use global material quality. |
| `FMaterialInstanceRenderProxy::GetParameterValue`, `RecacheMaterialInstanceUniformExpressions` | Resolve local overrides before parent values. Invalidate dependent caches on parent changes. Preserve Durin's render-thread isolation and deferred uniform publication. |

### Ownership and boundaries

| Owner | Authoritative state | Lifetime |
| --- | --- | --- |
| Engine material asset | Parent, authored defaults, local overrides, owned permutation resources and at most one lazily created proxy | Game thread through ordered retirement |
| `FMaterialResource` | Configuration, compile/admission state, diagnostics, accepted ShaderMap and its compiled properties | One per shader owner and configuration, retained through in-flight reads |
| `FMaterialRenderProxy` | Published parent link, local overrides and per-feature-level uniform caches | Stable across quality changes, reparenting and map replacement |
| Engine draw binding | Selected proxy, configuration, matching resource and effective draw properties including pipeline overrides | Coherent read for PSO preparation or drawing, retained where commands outlive publication |
| Renderer | View selection, pass policy and consumption of the resolved binding | No asset traversal or duplicated inheritance rules |

Keep Engine independent of Renderer and MaterialEditor. Share one property
composition rule between game-thread preparation and render publication.
Use existing configuration, binding, update and cache types where possible.
Keep MIR, Preshader bytecode, ShaderMap identity, asset serialization and
cooked formats unchanged. Exclude graph editing, compiler redesign and a
general dependency index rewrite outside material inheritance. Escalate a demonstrated format conflict
before expanding scope.

## Implementation Stages

### Stage 0: Establish behavior and migration coverage

Entry requires only the current checkout. Establish the comparison before
changing any public lookup.

- [x] Trace `GetMaterialResource`, `GetEffectiveProperties`, proxy getters,
  fallback, uniform access, PSO keys and proxy-pointer comparisons across
  Engine and Sandbox source and tests. Record which callers need program
  identity, effective draw state or per-view binding identity. Include
  retained mesh commands, thumbnails, post process, hit proxies and previews.
- [x] Use existing MaterialRuntimeTests, MaterialResourceTests and
  StaticMeshMaterialTests first. Fill observable gaps for M/A/B above,
  redundant and reversed overrides, missing configurations, pending and failed
  compilation, fallback recovery and simultaneous High/Low views. Separate
  expected rendered behavior from tests asserting obsolete pointer identities.
- [x] Capture a repeatable baseline using temporary counters for one parent,
  128 loaded children, eight visible children and two qualities. Compare
  repeated parent writes before a drain, a dynamic leaf edit, a quality
  switch and shader reload. Record resource, proxy, resolved input and
  uniform evaluation counts separately. Keep raw evidence under Build.
- [x] Exit when the caller inventory, baseline revision, fixture settings
  and passing behavior checks are recorded. Identify any pre-existing failures.

### Stage 1: Separate effective draw properties from compiled resources

Depends on Stage 0. M and A must share a program yet produce different
depth states before changing resource ownership.

- [x] In Engine, extend the existing draw selection to return the selected
  material and effective properties together. Compose accepted shader
  properties with the current compatible pipeline state, including inherited
  depth and sky handling. Skip incompatible maps. Select fallback resource,
  proxy, properties and uniforms as a unit.
- [x] Migrate `MaterialUpdateContext`, mesh and instanced mesh bindings,
  Renderer pass processors, shadows, hit proxies, thumbnails and PSO
  collection. Include relevant effective pipeline state in PSO request
  equality and hashing wherever resource identity formerly distinguished it.
  Keep shader selection keyed by compiled inputs.
- [x] Verify both orders of requesting opposite depth states for one map,
  including a cached draw after an edit. Check actual depth occlusion and
  fallback recovery with MaterialRenderingVulkanTests and PSO selection with
  MeshPSOPrecacheQualificationTests. Retire stale draws and invalidate depth
  history when required.
- [x] Exit when no draw or precache consumer infers instance depth from
  resource identity. The next stage can remove the extra resource without
  changing pass decisions.

### Stage 2: Make the shader permutation the sole resource owner

Depends on Stage 1. Apply the same lookup to authored and cooked materials.

- [x] Simplify `ResolveShaderResourceOwner` to one result. Remove
  `DrawingOwner`, depth-only resource allocation, borrowed map installation,
  pointer reconciliation and diagnostic copying in `FindMaterialResource`
  and proxy selection. Keep lookup allocation-free and preparation
  explicit. Invalid parent chains must terminate safely.
- [x] Route preparation, completion, cancellation, reload and cooked admission
  to the owner. On permutation gain or loss, reparenting and destruction,
  detach obsolete work and retire old state after readers finish. Reject
  late completions for the previous owner. Keep local diagnostics for broken
  chains without exposing a detached map.
- [x] Exercise MaterialResourceTests, MaterialCompilerTests and MaterialCookTests.
  Verify M/A/B across both configurations, including a static owner below A,
  switching back to inheritance and an async replacement. A depth edit alone
  allocates no resource and starts no shader job.
- [x] Exit when there is one resource per prepared owner/configuration,
  unprepared queries remain empty, and Stage 1 drawing checks still pass.

### Stage 3: Keep one render proxy per material interface

Depends on Stage 2. Preserve feature-level selection and cached mesh lifetimes.

- [x] Establish one stable proxy per interface and ordered retirement.
- [ ] Requalify global quality switches, feature-level caches, reload,
  fallback, defaults and preview teardown with MaterialSceneTests,
  MaterialResourceTests, MaterialThumbnailTests and MaterialEditingSessionTests.
  Recheck affected Stage 5 gates after the shared API change.

### Stage 4: Resolve inherited parameters during uniform evaluation

Depends on Stage 3. Reuse the existing deferred uniform queue.

- [x] Publish base defaults or instance-local overrides once per proxy,
  independent of the selected program. Preserve typed parameter identity,
  explicit empty textures and removal of an override. Publish a lifetime-safe
  parent proxy link even for ancestors with no draws. Reject cycles and obey
  the existing depth limit. Release old links after queued readers finish.
- [x] Resolve each required input locally then through parents when a dirty
  cache evaluates. Use the selected program's input mapping and existing
  Preshader. Leave world collections and primitive
  data in their existing scopes. Never read asset objects from mesh workers.
- [x] Publish local writes and invalidate dependent caches through scoped
  parent queries. Refresh instance rows in the editor. Preserve GC clearing, private graphs, reload, texture
  rebinding and the dynamic leaf fast path. Refresh depth eligibility through
  scene invalidation. Preserve logical buffer identity for parameter edits
  within the installed program.
- [ ] Requalify Stage 4 after removing selective invalidation and structural
  reuse. Check inherited values, texture edits, retained draws, program
  replacement and recovery, then refresh affected Stage 5 evidence.
- [x] Test nested scalar, vector and texture overrides, shadowing, clear,
  reparent, parent destruction, program replacement with equal layouts,
  late first use and retained snapshots. Use MaterialRuntimeTests,
  MaterialResourceTests, MaterialCollectionRenderQualificationTests and
  Vulkan pixel checks. Compare Stage 0 counts under identical settings.
- [x] Exit when ordinary parent writes build no descendant input arrays,
  unused children perform no eager uniform evaluation, and repeated writes
  before a drain yield one evaluation per requested dirty binding outside
  documented immediate checks. Remove temporary expanded input storage.

### Stage 5: Qualify the final ownership model and retire old contracts

Depends on Stages 1–4. Reuse passing evidence for unchanged inputs.

- [x] Remove parameter broadcasts, query sealing, historical draw policy,
  post-process proxy IDs and material thumbnail snapshots.
- [x] Deliver one complete map per compile, remove failure latches and
  move preparation and source checks out of drawing. Validate cooked inputs at load.
- [x] Separate map installation from proxy updates. Remove the material
  child index, query-carried transactions and repeated family discovery.
  Update package replacement, GC handling and component notification.
- [x] Preserve attached primitive proxies across internal material updates.
  Refresh automatic PSOs separately, group scene notifications and coalesce
  queued static command withdrawals. Keep unified shadow resubmission.
- [ ] Verify proxy identity and scene batching, PSO wake-up after request
  replacement and cached draw lifetime on the revised paths.
- [ ] Verify first delivery to existing proxies, reparenting, inactive
  quality isolation and retained uniform lifetimes after the split.
- [ ] Check shared requests, single-stage failures, inactive quality reload,
  cancellation and explicit retries in Editor and cooked Game where applicable.
- [ ] Requalify fallback, PSO selection, editor refresh and undo, package
  replacement, post-process submission and thumbnail readiness on the revised code.
- [x] Review Engine and Sandbox consumers again. Remove compatibility paths,
  unused resource property accessors and obsolete tests.
  Reconcile the baseline counts and investigate regressions in first use,
  repeated updates, shutdown and retained command lifetimes.
- [x] Build Win64 Debug Editor and Game separately with full coverage because
  shared Engine and Renderer interfaces cross module ABI boundaries. Include
  Sandbox consumers and run the then-current material boundary audit
  to verify Game remains free of shader production. Check affected consumer
  suites and MaterialCompileShutdownTests.
- [x] Export a fresh MaterialCookTests corpus. Replay MaterialCookGameDrawTests
  in separate Editor and Game processes using the same
  `DURIN_MATERIAL_GAME_CORPUS_DIR`. Run MaterialGamePreparationTests in Game.
  Verify nested overrides, both qualities, PSO state, missing or corrupt data,
  fallback and recovery without Game compilation.
- [ ] On native macOS run MetalShaderCookIntegrationTests and
  MetalCookedScenePreparationTests. Run MetalTypedGraphicsTests in Editor
  then Game with the same fresh `DURIN_TYPED_GRAPHICS_COOK_DIR`. Record native
  library loading, lifetime, PSO creation and replay. Keep this inherited
  gate open until executed.
- [x] Update [material ownership](../Runtime/Rendering/Materials/MaterialSystem.md),
  [dependency queries](../Runtime/Rendering/Materials/MaterialQueries.md),
  [load preparation](../Runtime/Rendering/Pipeline/LoadPreparation.md) and
  [preview lifecycle](../Editor/Architecture/Materials/MaterialEditorLifecycle.md)
  as each contract changes. Validate documentation and plans including archives.
- [ ] Close only with tested revisions, configurations, platform, skipped
  cases, static versus executed results and final-input applicability recorded.
  Follow the [build](../Agents/BuildAndRun.md), [test](../Agents/Testing.md)
  and [documentation](../Agents/Documentation.md) workflows throughout.

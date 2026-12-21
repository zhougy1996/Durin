# UE Texture Samplers and Material Uniform Updates Plan

Summary: Give texture resources ownership of sampler selection and recache affected material Uniforms when proxy textures are replaced.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

All six stages are complete. Materials use texture resource samplers
by default. Shared wrap and clamp remain explicit parameter choices.
Compatible changes preserve recorded draws and retained commands.
[Stage 5](#stage-5-verify-ordered-draws-and-retire-obsolete-contracts)
records the final validation and platform coverage.
The [proxy lifetime handoff](../../UEMaterialProxyLifetimeCleanup.md#stage-3-verify-the-rendering-handoff)
is complete. Owner updates replace texture-side borrower discovery.

See [Texture System](../../../Runtime/Assets/Families/TextureSystem.md),
[Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md) and
[Render Resource Lifecycle](../../../Runtime/Rendering/Pipeline/RenderResourceLifecycle.md).

Stage 3 texture lifetime validation on 2026-12-19 used `ca7176cd2` plus
these changes on Win64 Release Vulkan with Tracy OFF. The Editor all
build, 21 threaded targets, 11 inline targets and bounded startup and
shutdown passed. SandboxGameReceipt and both Game targets passed with
a fresh cook. Checks include ordered access during replacement, incremental
GC behind a blocked render command, retained proxy evaluation after purge
and default texture teardown. Reports in `Build/` are `SamplerGC.xml`,
`SamplerGCInline.xml`, `SamplerGCStartup.xml` and `SamplerGCGame.xml`.
Metal and contention cost were not measured.

Stage 3 simplification on 2026-12-19 used `2e3ce1f4d` plus these changes,
Win64 Release Vulkan with Tracy OFF. The Editor all build, 19 threaded
targets, 11 inline targets and bounded startup and shutdown passed.
SandboxGameReceipt built and both Game targets passed after a fresh cook.
The batch test checks affected users and overrides. The cube test checks
the evaluated sampler against the actual proxy and replacement resources.
Editor compilation deduplicates a batch. Cooked requests publish individually
without scanning pending requests. Reports in `Build/` are `SamplerSlim.xml`,
`SamplerSlimInline.xml`, `SamplerSlimStartup.xml` and `SamplerSlimGame.xml`.
Metal was not run.

Stage 3 validation before simplification used `2e3ce1f4d` on 2026-12-19,
Win64 Release Vulkan with Tracy OFF. Editor all and SandboxGameReceipt
built. All 18 threaded and 11 inline Editor targets and two threaded Game
targets passed with fresh cooked inputs. The two-texture test checks one
refresh per effective user, overrides, late instances, allocation reuse
and rebinding after release. The cube test checks the cached filter
transition from proxy to real resource. Reports under `Build/` are
`SamplerS3Done.xml`, `SamplerS3DoneInline.xml` and `SamplerS3DoneGame.xml`.
Metal was not run.

Stage 2 shutdown cleanup on 2026-12-19 passed on `ad0f3acbe` plus this
change, Win64 Release Vulkan with Tracy OFF. Nine threaded Editor targets,
three inline targets, bounded startup and exit, and two Game targets passed.
The Game tests reused the unchanged Stage 2 cooked inputs. The Cook test
covers first-load and reload failures on one device. Reports under `Build/`
are `SamplerExit.xml`, `SamplerExitInline.xml`, `SamplerExitStartup.xml`
and `SamplerExitGame.xml`. Metal was not run.

Stage 2 validation on 2026-12-19 used `ad0f3acbe`, Win64
Release, Tracy OFF and Vulkan. Editor all and SandboxGameReceipt built.
All 18 threaded Editor targets and 11 inline targets passed. The three
targets with subsequent test additions also passed a threaded rerun.
Coverage included reflected edits, authored save and reload, cooked property
round trips, proxy and real sampler identity, differing LOD limits, cube
clamping and bounded application shutdown. Both Game
targets passed with fresh material fixtures and a new WaterBodiesDemo cook.
Reports under `Build/` are `SamplerS2.xml`, `SamplerS2Inline.xml`,
`SamplerS2Final.xml`, `SamplerS2Startup.xml` and `SamplerS2Game.xml`.
Both presets returned to Tracy AUTO. Metal was inspected only.

Stage 2 supersedes the Stage 1 lifetime choice. Like UE, Durin strongly
retains transient default texture assets. The application initializes the
RHI once and releases defaults before object shutdown. Independent native
test environments own their cleanup. They impose no runtime restart
requirement or render-thread shutdown notification.

UE 5.8 selects filters via device profiles and LOD groups. Durin has no
equivalent profile policy. Default resolves to trilinear. Vulkan forwards
anisotropy and bias in VulkanTexture.cpp, and MetalResourceDescriptors.cpp
accepts integral anisotropy up to 16 and bounded bias. Durin lacks a common
device limit query for those settings and Vulkan does not explicitly enable
sampler anisotropy. Texture assets therefore request neither anisotropy nor
bias. The cache still distinguishes both fields. UE's extra deferred-pass
sampler has no consumer in Durin's material layout.

Stage 1 validation on 2026-12-19 used `30c53bd20`, Win64
Release Editor, Tracy OFF and Vulkan. All 14 threaded and nine inline
targets passed, including TextureCookIntegrationTests, MaterialRenderingVulkanTests
and AssetPackageReloadVulkanTests in both modes. Checks covered shared
defaults, independent release, stable references, cube sampling, GPU budget
rejection, successful reload and first-decode failure. Reports are
`Build/SamplerS1Final.xml` and `Build/SamplerS1Inline.xml`. Metal and
standalone cooked Game remain untested for this stage.

## Goal

Match the UE 5.8 resource and material paths for ordinary 2D and cube
textures. A proxy borrows its default resource's texture **and sampler**.
After a real upload, affected materials reevaluate their Uniform expressions
against the current resource. A compatible change preserves the logical
Uniform buffer and retained mesh commands. Previously recorded draws keep
their original texture and sampler.

Use the existing object cache and material update machinery. Do not prebind
the final sampler on a proxy, add a sampler indirection to the RHI, patch
recorded descriptors, scan render resources, poll each frame or maintain a
parallel dependency registry. Keep volume density readiness, virtual
textures, terrain-specific sampling and unrelated pass samplers out of scope.

## Implementation Stages

### Stage 0: Trace resource ownership and update dependencies

Reviewed against `D:/Programs/UE_5.8/Engine/Source/Runtime` and the Durin
baseline. These findings define the migration and its acceptance cases.

- [x] Trace default resource ownership through UE `Engine/Private/Texture2D.cpp`
  (234, 1085), `Rendering/Texture2DResource.cpp` (48, 100) and
  `TextureCube.cpp` (406, 447, 497, 549). Durin currently selects a shared
  RHI allocation with `ProxyUsage` or `bProxy`.
- [x] Trace the cache in UE `RenderCore/Private/RenderResource.cpp` (449),
  filtering and addressing in `Rendering/StreamableTextureResource.cpp`
  (135, 273) and sampler selection in `Materials/MaterialUniformExpressions.cpp`
  (1712, 1765). Durin caches material descriptions in `SurfaceMaterial.cpp`.
  Its glTF importer can bind one image with multiple sampler descriptions.
- [x] Trace UE `TextureCompiler.cpp` (236, 587), `ObjectCacheContext.cpp`
  (992), `Texture.cpp` (4588) and `Materials/MaterialRenderProxy.cpp` (651, 695).
  UE batches affected interfaces after compilation and requests compatible
  recaching. At baseline Durin lacked the texture query and cleared the
  asset pointer during parameter publication. Stage 3 removed both gaps.

### Stage 1: Reference default texture resources

Depends on Stage 0. Keep the existing material sampler behavior until
the recache path is ready.

- [x] Give the shared color, flat normal, zero mask and checker cube defaults
  real, non-proxy texture resource owners. Initialize them before borrowing,
  prevent recursive default creation and retire them after borrowers and
  queued work, before device teardown. Cover headless RHI and application exit.
- [x] Select defaults from the asset family and usage at resource creation.
  Pass the matching resource as `ProxiedResource`. Derive `IsProxy()` from
  that pointer. Borrow its allocation in `InitRHI` and forward resource
  dimensions. Preserve CPU data readiness for import, cook and thumbnails.
- [x] Remove `ProxyUsage`, `bProxy`, `ETextureProxy`, `GetTextureProxy_RenderThread`
  and the separate raw allocation array once all consumers migrate.

Exit when two loading assets reference the same default resource, release
independently, and replace their allocations without changing reference
identity. Verify that failed loads, reload rejection and teardown leave
no dangling default resource.

### Stage 2: Put sampler state on texture resources

Depends on Stage 1. Establish resource ownership before switching Uniform
consumers. Keep the existing material path as the sole publisher until Stage 4.

- [x] Move sampler reuse to a RenderCore cache keyed by the full effective
  sampler description. Share matching states across materials and textures,
  synchronize creation with render work and release the cache with the device.
- [x] Persist asset filter and address settings through edit, save, reload
  and cook. Resolve 2D policy from asset and supported device settings.
  Use clamp on all cube axes. Record unsupported UE profile, anisotropy,
  mip bias and deferred sampler features against actual backend capabilities.
- [x] Have real and default resources acquire their sampler in initialization.
  Proxies borrow the default resource's sampler alongside its texture. Preserve
  the previous resource during an asynchronous rebuild.

Exit when equal descriptions share a sampler, distinct descriptions remain
distinct and a pending asset with deliberately different final settings uses
the default resource's sampler. Verify release before device teardown.

### Stage 3: Discover affected materials and recache Uniforms

Depends on Stage 2. Land the update path before activating texture-owned
sampling. Use the same path for editor builds and asynchronous cooked loads.

- [x] Extend Durin's `FObjectCacheContext` with `GetMaterialsAffectedByTexture`.
  Start with UE's scoped lookup built once per completion batch. Resolve
  effective texture use across base materials, functions, inherited and
  overridden parameters, dynamic instances and static permutations.
  Deduplicate interfaces across textures. Respect discovery lifetime, GC,
  pending destruction and unpublished reload candidates.
- [x] Collect successfully published changes after texture compilation or
  cooked decode. Order render work after replacement initialization. Route
  sampler-affecting edits, reloads and successful retries through the same
  material update entry points. Ignore canceled or obsolete publications.
  A direct replacement may refresh Uniforms even with identical sampling.
- [x] Resolve the current resource and its sampler on the render thread
  during normal Uniform evaluation. Preserve thread
  ownership and queued resource lifetimes. Cover materials created after
  discovery through their initial publication.
- [x] Align resource publication and destruction with UE Texture.cpp
  (237, 300, 444, 1332). Keep material asset handles through evaluation,
  order render-thread release before GC finalization and verify that a
  retained proxy can evaluate after the asset is gone.
- [x] Implement UE's `CacheUniformExpressions(false)` behavior using
  `FMaterialRenderProxy` and the existing deferred Uniform queue. Order
  concurrent readers before mutation. Reevaluate before the next dependent
  draw. Reserve buffer recreation and static draw invalidation for changes
  requiring them, including incompatible layouts. Avoid unconditional
  `AllRenderState` updates for compatible completion.

Exit when one batch covering multiple textures refreshes each affected
interface once, unrelated interfaces stay untouched, and inherited overrides,
late completion, deletion and reload are safe. Demonstrate that a stale
resource sampler cannot survive a successful recache.

### Stage 4: Select sampler sources and migrate content

Depends on Stage 3. Switch material evaluation and all consumers together.

#### Content mapping

- Omitted legacy sampling fields use FromTextureAsset. Default 2D assets
  repeat and cubes clamp. Both use linear mip filtering. Trilinear repeat
  and clamp independent of the asset use SharedWrap and SharedClamp.
  Ownerless references use SharedWrap by default and can request either
  shared source. Missing or mismatched bindings use the typed fallback.
- Before resaving non-default legacy material or instance settings, move
  point, bilinear, mirror and per-axis addressing to the texture. Duplicate
  the asset for conflicting settings and change the corresponding reference.
  The tagged loader does not convert custom axis fields into new assets.
  Import glTF into a fresh destination to regenerate variants. Recook
  after migration.
- glTF image identity includes usage, derivation, filter and both wrap axes.
  Nearest and linear without mipmaps clamp LOD to zero. Matched min/mag
  filters preserve the selected mip mode. Reject independent min/mag
  filters that the texture policy cannot represent.

Unconnected function inputs evaluate a constant fallback and carry no
sampler state. Connected inputs inherit the texture parameter's source.
Program format 34 and cooked map schema 5 invalidate previous derived
programs and cooked maps. Sampler-only edits reuse shader identity. Texture
variant settings are asset properties and leave identical pixel payloads
eligible for the same texture build cache entry.

#### Checklist

- [x] Use UE's texture-asset source by default and support shared wrap and
  clamp sources. Publish the stable texture reference and selected sampler
  together. Keep missing or incompatible inputs dimension-correct. Define
  the supported source for external references lacking an asset owner.
- [x] Migrate material expressions, functions, instances, serialization,
  shader and derived-data keys, editor controls and glTF import. Before
  removing old fields, document the mapping for legacy assets and glTF
  images reused with different filters or addressing. Preserve distinct
  sampling through asset variants where shared sources cannot express it.
  Report unrepresentable settings explicitly. Verify round trips and recook.
- [x] Remove redundant per-binding sampler descriptions and tests requiring
  old ownership. Keep one texture and
  sampler per field. Exercise an actual proxy-to-real sampler change in this
  stage before accepting the switch.

Exit when real draws distinguish texture, shared wrap and shared clamp
sources. The same image sampled with different imported settings must retain
its intended pixels through reload and cooked execution.

#### Validation on 2026-12-20

Win64 Debug Vulkan on `b0dfeac49` plus this change. Editor all and
SandboxGameReceipt built. Under `Build/`, `Sampler4.xml` records 22
threaded Editor targets, `Sampler4Inline.xml` five inline targets and
`Sampler4Game.xml` two threaded Game targets. All passed. Metal was not run.

MaterialCookTests imported a single glTF image with two address modes,
saved and unloaded the products, then reloaded both texture variants and
cooked the corpus into `Sampler4FinalCorpus`. Game draws at U=1.255
distinguished point wrap, point clamp, linear wrap and linear clamp by
pixel color. The cube test inspected the Uniform sampler table through
the first-load transition from linear clamp to bilinear clamp. A fresh
WaterBodiesDemo Cook wrote 15 packages under `Sampler4Water`.

### Stage 5: Verify ordered draws and retire obsolete contracts

Depends on Stage 4. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows. Reuse applicable evidence.

- [x] Use deterministic 2D and cube inputs. Choose UVs or filter footprints
  that distinguish the proxy sampler from the real sampler even with the
  same final image. Record draws before and after completion. Check pixels,
  both binding entries, logical Uniform identity, retained command slot and
  primitive revision. Include a shared-source control and a layout-change control.
- [x] Cover first load, replacement, sampler-only edit, explicit release,
  failed compilation, cancellation, retry, GC, package reload and shutdown.
  Preserve P5's boundary that explicit release ends sampling until rebinding
  or replacement.
- [x] Validate affected Engine, Sandbox and RoadWeaver consumers. Use Editor
  and freshly cooked Game for serialized sampler settings and both inline
  and threaded Vulkan for command ordering. Start with TextureCookIntegrationTests,
  MaterialRuntimeTests, MaterialRenderingVulkanTests, SceneImportVulkanTests,
  AssetPackageReloadVulkanTests and MaterialCookGameDrawTests. Include changed
  editor, thumbnail and backend owners. Record platform gaps and tested inputs.
- [x] Update [Texture System](../../../Runtime/Assets/Families/TextureSystem.md),
  [Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md) and
  [Render Resource Lifecycle](../../../Runtime/Rendering/Pipeline/RenderResourceLifecycle.md).
  Close with evidence that no alternate publication or lookup path remains.

The ordered draw test uses an 8 by 8 red and blue image at U=0.49.
The cube samples the same footprint on +X at (1, 0, 0.02). The first
draw uses a linear checkerboard proxy. The real texture selects red
with nearest filtering and blends both colors after a trilinear edit.
Shared clamp still blends after an asset edit to nearest. Readback of
each prior output waits until the next draw is recorded. No draw occurs
between explicit release and replacement.

The test checks the allocation, both Uniform table entries and the
retained command's Uniform binding. A full parameter refresh following
texture invalidation previously reinstalled the program and discarded
the Uniform and command slot. Value updates now preserve both and the
primitive revision. Adding a scalar to the layout forces a new Uniform
and advances the revision. Package reload checks the material binding
after rejection and again after restoring the saved asset.

The builder's separate SetTexture entry point and its three test uses
are gone. A source and test search across Engine, Sandbox and RoadWeaver
found no remaining material sampler descriptor builder or separate
sampler list. WriteBoundParameter selects the sampler during evaluation.
SurfaceMaterial writes the retained pair into the Uniform table and
uses the RenderCore cache for missing bindings.

#### Validation on 2026-12-20

Win64 Debug Vulkan on an RTX 3090, Tracy AUTO, using `bd031a853` plus
these changes. Editor all and SandboxGameReceipt built. TextureTests
covers failed application, cancellation and retry. Texture cook and
material tests cover release and GC. The bounded application startup
and shutdown case passed. Game used `Sampler5FinalCorpus` from the
Editor material cook and a fresh 15-package WaterBodiesDemo cook under
`Sampler5Water`. The two threaded Game tests passed. Metal was not run.

The threaded Vulkan integration run exposed a race in the resource
factory test. Starting a render queue schedules default texture setup
on the immediate list while the test records directly. Removing that
second writer and the manual game thread registration leaves the RHI
thread in place. The complete Vulkan integration target passed with
both execution settings after this change.

Reports under `Build/` include `Sampler5.xml` (28 threaded Editor targets
across Engine, Sandbox and RoadWeaver), `Sampler5Inline.xml` (eight inline
targets), `Sampler5RHI.xml` and `Sampler5RHIInline.xml` (backend reruns),
`Sampler5Shutdown.xml` and `Sampler5Game.xml`. All passed.

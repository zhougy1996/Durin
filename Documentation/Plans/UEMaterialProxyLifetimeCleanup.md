# UE Material Proxy Lifetime Cleanup Plan

Summary: Retire material texture borrows through ordered owner updates, remove per-texture render resource scans and simplify redundant object reference checks.

Last reviewed: 2026-12-20

Status: Active
Completed:

## Current Status

Stage 3 complete. The rendering handoff is ready for sampler selection.
Stages 4 and 5 remain open for independent object cleanup.

The next change to this binding path belongs to
[texture sampler Stage 4](Archive/2026-12/UETextureSamplersAndMaterialUniformUpdates.md#stage-4-select-sampler-sources-and-migrate-content).
That plan owns sampler selection, import, serialization and content migration.
The later object cleanup here is independent of sampler selection.

## Goal

Follow UE 5.8's division of responsibility. A material owner publishes and
ends texture borrows. A texture releases its resources and waits for prior
render work. A submitted draw retains its RHI references. Keeping a proxy
alive after owner release never authorizes another asset read.

| Event | Required outcome |
| --- | --- |
| Ordinary collection | Reachable material references keep their textures alive. Unreachable owners stop further reads before texture deletion, regardless of sweep order. |
| Parameter change or successful reload | Affected proxies receive the new effective value in order. A failed reload leaves the previous bindings usable. |
| Forced texture deletion with live materials | Each affected binding selects its surviving inherited value or typed fallback before deletion. External RHI references and unrelated overrides survive. |
| RHI release and recreation | Live proxies can rebuild from valid inputs. Retired owners cannot resume publication. |
| Owner destruction | Close publication, cancel deferred work and end borrows even when another reference retains the proxy. Already submitted draws finish safely. |

Keep direct hard reads and generation-checked identities. Do not add a
reverse registry, render-owned GC roots, pointer cache, second Uniform
publisher, global flush or object-array read lock. Object-array chunking,
incremental marking and new handle encodings remain outside scope.

## Implementation Stages

### Stage 0: Trace borrowers and reproduce lifetime gaps

- [x] Compare local UE 5.8 under `D:\Programs\UE_5.8\Engine\Source\Runtime`.
  Trace `Engine/Private/Materials/MaterialInstanceSupport.h`,
  `MaterialInstance.cpp`, `MaterialRenderProxy.cpp`, `MaterialUniformExpressions.cpp` and
  `Engine/Private/Texture.cpp`. Record the actual forced-deletion path
  separately from ordinary GC and resource recreation.
- [x] Trace Durin's material publication, configured proxies, queued parameter
  copies, cache cancellation, final reference release and texture fences.
  Include standalone proxies, undrawn proxies, missing shader maps, renderer
  restart and shutdown after command admission closes.
- [x] Exercise RHI release followed by a deferred drain without a shader map,
  texture retirement and later shader publication. Establish whether the
  proxy still has a borrow. Cover both orders of owner and texture destruction.
- [x] Identify the earliest reliable point to capture affected live owners
  before garbage marking or reference elimination hides the old relationship.
  Compare `PackageReload.cpp` with `ObjectCacheContext.cpp`, where ordinary
  queries reject garbage and private graphs. Check direct garbage marking,
  hierarchy marking, undo retention and same-address reconstruction.

Exit with a short table of publication sources, last possible reads and
the operation that ends each borrow. Record the selected forced-deletion
path and any justified UE differences before changing ownership.

#### Audit at `288170005`

UE 5.8 ObjectTools.cpp calls ForceReplaceReferences with null before
forced deletion. MaterialInstanceSupport.h stores texture pointers.
MaterialInstance.cpp marks retiring proxies and cancels deferred Uniforms.
MaterialRenderProxy.cpp separates RHI release from owner retirement.
MaterialUniformExpressions.cpp reads the current resource. Texture.cpp
orders resource release and a fence without searching materials.

A temporary MaterialRuntimeTests probe on Win64 Debug reproduced the gap
(CTest log `20261220-003140-843331-23680-ctest.log`). After RHI release and
a no-map drain the standalone proxy was uninitialized. After texture GC and
map publication, writing the same field with null changed the update count
from 1 to 2. The old search missed the borrow. The probe compared values
without dereferencing a freed asset. Replace it with a binding-level test.

| Publication source | Last access and retirement |
| --- | --- |
| Default and configured owners, full snapshots and field updates | Queue corrected values after eliminable edges change. Include inherited and dynamic users through existing parent edges. Never depend on shader readiness or RHI membership. |
| Successful package replacement | Existing reload captures users before remapping. Keep rollback free of publications. Ordinary texture discovery excludes garbage and private graphs. |
| Explicit or hierarchy garbage | Use the collector's actual edge elimination to identify live owners before sweep. Coalesce changes after traversal. Protected history edges retain the allocation independently. |
| Both owners unreachable | Finish ordering all owner cancellations before the final deletion fence, even when texture BeginDestroy runs first. Reconstruction waits for readiness before reusing the address. |
| Standalone test proxies | No production creator outside material owners. Require explicit end of asset access or counted external references. Dropping a temporary reference cannot retire the owner. |
| RHI restart and stopped queues | Resource release can be temporary. Close owner admission permanently even with no queue. Submitted draws retain RHI resources. |

### Stage 1: Separate owner retirement from RHI release

Depends on Stage 0. Keep the existing texture scan until Stage 2.

- [x] Centralize deferred cancellation in `FMaterialRenderProxy`. Remove
  repeated queue erasure and flag resets from owner release, `ReleaseRHI()`
  and final reference release. Preserve the distinction between a request
  for future cache updates and actual pending queue membership.
- [x] Make owner retirement one ordered operation for default and configured
  proxies. Close game-thread publication before callbacks, reject late full
  snapshots and individual updates, and clear borrowed parameters. Keep
  final counted release responsible for destruction.
- [x] Audit the free release helper, friendship, flags and forwarding calls.
  Remove those with no remaining independent responsibility. Exercise
  repeated release, retained draws, RHI recreation and stopped queues.

Exit when live proxies rebuild after RHI release, retired proxies cannot
evaluate or requeue, and dropping a temporary reference leaves a live owner
usable. Verify submitted bindings independently of proxy reevaluation.

Win64 Debug Editor passed MaterialRuntimeTests, MaterialRenderingVulkanTests
and RendererResourceReloadVulkanTests (`Build/ProxyOwner.xml`). The retained
configured proxy rejects late publication after repeated owner release.

### Stage 2: End texture borrows at the owning update boundary

Depends on Stage 1.

- [x] Reuse normal parameter publication for replacement and reload. For
  forced deletion, capture affected owners at the Stage 0 boundary and
  publish corrected effective values after reference changes. Deduplicate
  by affected owner within the operation. Keep ordinary GC free of per-texture
  discovery. Cover inherited, dynamic and configured instances and private
  graphs. Give every standalone borrower an explicit end of access.
- [x] Prove ordering for queued updates, cancellation and the last possible
  read before asset deletion. A fence covers earlier commands only. Include
  assets without an initialized RHI reference and batches where both sides
  are unreachable. Keep CoreDObject independent of material types.
- [x] Block render progress during replacement and incremental purge, then
  resume. Assert the affected proxy's binding and unaffected overrides,
  including multiple fields sharing one texture. Avoid global counters as
  proof that a particular proxy was rebound. Test successful and failed
  reload, retained draws and dimension-correct fallbacks.
- [x] Once every borrower is covered, delete `ReleaseTexture_RenderThread()`,
  its queued scan, texture friendship and initialization used solely for
  discovery. Consolidate final fence placement in the texture release path.
  Preserve resource enumeration needed for device-wide RHI teardown.

Exit when texture destruction never walks global render resources, the
deferred queue or all materials to find borrowers. Verify no late command
can reintroduce a retired pointer. Do not move the same scan into GC or
silently weaken forced-deletion behavior.

The collector batches only traversed owners with eliminated edges.
Material interfaces walk their existing child index once per affected key
and reuse full parameter publication. This also handles private graphs and
retained garbage without broadening public discovery. Explicit null
overrides retain their typed fallback. No replacement command runs on a
failed package reload. The first purge poll orders the texture fence after
all owner retirements, including for never-initialized textures.

Win64 Debug Editor threaded results are in `Build/ProxyRebinding.xml`.
The blocked Vulkan test checks individual bindings after the missing-map
drain, including two fields sharing one texture, a configured proxy, a
surviving asset and an external reference. The runtime test covers both
outer orders, standalone retirement and rejection of late material changes.

### Stage 3: Verify the rendering handoff

Depends on Stage 2. Follow the [build](../Agents/BuildAndRun.md) and
[test](../Agents/Testing.md) workflows. Reuse passing results when relevant
inputs are unchanged.

- [x] Cover MaterialRuntimeTests, MaterialRenderingVulkanTests,
  RendererResourceReloadVulkanTests, TextureCookIntegrationTests,
  AssetPackageReloadTests and AssetPackageReloadVulkanTests. Exercise
  threaded and inline RHI execution for affected render paths, bounded
  shutdown and cooked Game draws with current inputs.
- [x] Inspect a batch retirement with unrelated resources and repeated
  bindings. Verify the global searches and premature initialization are
  gone. Use temporary tracing if needed. Support timing claims only with
  comparable captures.
- [x] Update [Material System](../Runtime/Rendering/Materials/MaterialSystem.md),
  [Texture System](../Runtime/Assets/Families/TextureSystem.md) and the
  sampler plan. Reconcile [render resource lifecycle](../Runtime/Rendering/Pipeline/RenderResourceLifecycle.md)
  if release semantics changed. Record revision, configuration, reports
  and untested backends.

Exit with the rendering work independently verified and ready for sampler
selection. Later cleanup must preserve these results or rerun affected gates.

#### Verification on 2026-12-20

Win64 Debug, Vulkan. Tested `0e11cc0bf` with the registration correction in
this Stage 3 commit. StaticMeshRenderPreparationVulkanTests caught one
live CPU-only proxy at shutdown. Register on retained texture or sampler
bindings and deferred Uniform publication. The corrected shutdown passed
in both modes. Editor `all` and Game `SandboxGameReceipt` built successfully.

| Report under `Build/` | Passing CTest entries |
| --- | --- |
| `ProxyRebinding.xml` | 8 threaded run entries covering the six required targets, static mesh preparation and CoreObjectTests |
| `ProxyLifetime.xml` | 11 additional entries covering transactions, replacement, persistence, compilation, Cook, world and project consumers |
| `ProxyLifetimeInline.xml` | 9 inline entries covering material, texture, reload, mesh and scene import paths |
| `ProxyLifetimeStartup.xml` | BoundedTickExitUsesNormalApplicationShutdown |
| `ProxyLifetimeGame.xml` | MaterialCookGameDrawTests and CookedWaterBodiesDemoVulkanTests, threaded with fresh material corpus and a non-incremental 15-package Cook |

The repeated-field Vulkan case keeps unrelated resources live while a
configured proxy remains uninitialized. Source inspection found the only
remaining proxy resource enumeration in device-wide RHI teardown. No
timing comparison was made. Metal and other platforms were not exercised.

### Stage 4: Remove redundant pointer and collector work

After the rendering handoff, address independent cleanup in small changes.

- [ ] Let `FObjectKey::ResolveObjectPtr()` own game-thread, generation and
  pending-kill checks. Remove duplicate checks in strong acquisition, reads,
  root enumeration and weak access where no callback intervenes. Preserve
  validation of untrusted raw addresses and exact inspection of retained garbage.
- [ ] Audit `ResolveObjectKey()`, `IsObjectKeyNull()` and repeated typed
  conversions. Remove pure forwarding where callers can use the underlying
  operation. Keep forward declarations and pointer adjustment correct.
- [ ] Use mutable traversal for writable array elements and map values.
  Audit generated and native adapters before removing const traversal
  fallbacks. Check struct keys containing references separately from direct
  object keys. Preserve supported layouts and test removal without mutating
  hashed keys in place. Remove `FKeyCollector` and detached key copies only
  if the remaining supported schemas make them unnecessary.
- [ ] Search Engine, Sandbox and RoadWeaver source, generated output and
  tests for shared API consumers. Cover CoreObjectTests,
  CoreObjectReplacementTests, CoreTransactionContractTests, EditorObjectTests,
  package persistence, reload and affected project targets. Use the Editor
  all build for foundational header or ABI changes.

Exit with one owner for each surviving check, passing stale-generation,
forced-GC, undo and replacement cases, and updated
[GC](../Runtime/ObjectSystem/GarbageCollection.md) and
[transaction](../Runtime/ObjectSystem/Transactions.md) guidance as needed.

### Stage 5: Decide whether object indexing needs separate work

Depends on Stage 4. This is a decision only.

- [ ] Compare UE's `UObjectBase::InternalIndex` and `FUObjectItem` reference
  count with Durin's `ObjectToSlot` and native strong-reference table.
  Identify callers checking an address without dereferencing it, surviving
  strong owners after forced deletion, exact replacement counts, slot reuse
  and same-address reconstruction.
- [ ] Record the measured cost or concrete maintenance problem for each
  proposed change. Keep the existing representation unless a simpler design
  preserves those behaviors. Put justified storage changes in separate work.

Exit with a keep or change decision for each table and final validation
evidence. No object layout or reference-count migration is required here.

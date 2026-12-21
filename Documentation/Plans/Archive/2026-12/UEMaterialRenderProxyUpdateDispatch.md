# UE Material Render Proxy Update Dispatch Plan

Summary: Separate structural installation, parameter writes and texture recaching at their sources, then retire redundant proxy dispatch and Uniform cache contracts.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

Stages 0–6 are complete. Stages 0–3 started from Durin `fc9c0afa2`.
The [completed Uniform cleanup](UEMaterialRenderProxyAndUniformCleanup.md#current-status)
provides the baseline. The comparison uses UE 5.8.2 (CL 56702186).
Pointer, collector and object index work stays in the
[proxy lifetime plan](../../UEMaterialProxyLifetimeCleanup.md#implementation-stages).

### Stage 6 implementation

Based on Durin `f6adb7ca8`. The production audit covered material and
instance edits, graph edits, first installation, compilation result
emplacement and both shader reload scopes. Every construction bypassed
static recaching. No production site requested a platform override.
Engine, Sandbox and RoadWeaver have no remaining callers of the retired
dispatch APIs or context options.

Removed `EOptions`, its default mask, the platform argument and the
context's active flag. Removing `ReregisterComponents`, `RecreateRenderStates`
and `SyncWithRenderingThread` eliminated the global component scan,
registration storage and context flushes. Removing `SkipUpdateStaticDrawLists`
leaves scene-local retirement in render command order. Prepared resources
and pinned proxies publish for the active backend. An inactive resource
regression checks isolation without creating a second device.

Removed `SkipRecacheStaticPermutations` and the inverse scheduling branch.
`DMaterialInstance::SetStaticBoolOverrideByInfo` refreshes compile inputs
and calls `InvalidateMaterialCompilation` on change. Material owners
schedule edits before publication. The package round-trip test enables
a static override, verifies a different shader map ID, then disables it
and checks parent resource reuse. Parent-before-child publication,
explicit loading roots and targeted component PSO refresh remain.

### Final validation

Win64 Debug passed the Editor all build and 21 threaded targets
(`Build/Dispatch6.xml`). Coverage includes material runtime, compile
completion and shutdown, editor and reload, scene contracts, PSO refresh,
incremental GC, texture completion, rejected package replacement,
Sandbox and RoadWeaver. Material rendering, static mesh preparation
and directional shadow tests also passed with inline Vulkan
(`Build/Dispatch6Inline.xml`), covering ordered draws, depth changes,
sampler replacement and compatible and incompatible layouts.

Game preparation and draw tests passed against the fresh
`Build/Dispatch6Corpus` cook (`Build/Dispatch6Game.xml`). Sandbox Editor
initialized threaded Vulkan, completed three ticks and exited normally
(`Build/Dispatch6Smoke.log` and
`Build/.agent-state/logs/20261220-132718-320983-31540-DurinEditor.log`).
The backend isolation test uses an inactive configuration. Metal was
not run on this Windows host. No performance comparison was made.

### Stage 5 implementation

Based on Durin `3d00976d8`. Removed the public `RecreateUniformBuffer`
argument and the private `InvalidateUniforms` forwarding method.
Invalidation waits for recording readers, clears CPU data and published
map validity, then queues previously requested work. Installation checks
the retained `PublishedLayout` to decide whether to release the RHI buffer.

The deferred drain selects one complete shader map per eligible proxy.
CPU evaluation and the renderer's publication callback use that map.
Independent CPU reads still accept incomplete programs. `IsEvaluatedFor`,
`IsUpToDate` and `RequiresNewBuffer` answer different questions. Demand
survives a mapless drain and owner release cancels it.

Mesh-pass coverage switches from a compiled scalar layout to an empty
layout. Vulkan tests exercise installation after a mapless drain without
a manual invalidation, invalidation during publication, compatible
reinstallation, explicit resource release with a recording reader and
recreation on renewed demand. Ordered sampler draws retain the old output
and verify compatible reuse before a changed layout replaces the binding.

Win64 Debug passed the Editor all build and 21 threaded targets including
Sandbox and RoadWeaver (`Build/Dispatch5.xml`). Material rendering, static
mesh preparation and directional shadows passed in inline Vulkan
(`Build/Dispatch5Inline.xml`). Game preparation and draw tests passed
with the fresh `Build/Dispatch5Corpus` cook (`Build/Dispatch5Game.xml`).
Metal was not exercised.

### Stage 4 implementation

Based on Durin `dbdfbdf6a`. Direct setters and context submissions now
share `FMaterialUpdateContext::Apply_RenderThread`. It compares the pending
resource states before installation and combines scene retirement and
occlusion notifications. Compatible resource switches and explicit full
replacements share `ReplaceParameters`. Sparse mutation uses one ordered
lookup and observes old depth before writing. Uniform encoding and
occlusion checks share field type and float range validation.

Two exceptions remain necessary.

- A hit-proxy draw can retain its commands across a switch to a distinct
  resource with the same map, properties, compiling state and values.
  Preserve that case when the old resource also stays compatible. The
  same resource can already have changed maps in place.
- `bHasValidatedOpaqueDepth` remembers successful depth validation across
  consecutive numeric writes. Uniform invalidation alone loses that fact.
  Keep the bit to avoid eager evaluation or unnecessary history loss.

Regression coverage includes identical Vector4 writes at shader precision,
equivalent resource switches, in-place map loss and a batch combining a
structural retirement with different values on a compatible child.

Win64 Debug passed the Editor all build and 21 threaded targets including
Sandbox, RoadWeaver, directional shadows and water (`Build/Dispatch4.xml`).
Material rendering, static mesh preparation and directional shadows also
passed in inline Vulkan (`Build/Dispatch4Inline.xml`). Game preparation and
draw tests passed with the fresh `Build/Dispatch4Corpus` cook
(`Build/Dispatch4Game.xml`). Metal was not exercised.

### Dispatch audit

- Base graph code, domain, static permutations, parent and pipeline edits
  use structural publication. Depth write policy alone can change without
  a shader change. Reparenting also refreshes inherited bindings and
  component PSO requests. Invalidation and synchronous results share the
  edit's context. Later completion, failure and shader reload may publish
  independently. Explicit loading roots survive the public discovery filter.
- Initialization, post-load and owner-local invalidation can install
  resources without discovering children. First lookup and default quality
  changes install the selected entry without requesting a compile.
  Pre-start edits retain CPU state. GC still repairs borrowed references
  before retirement, including when the render thread is stopped.
- Declaration edits without new code and editor binding repair use full
  rebinding. Asset replacement refreshes dependencies and current bindings.
  Incompatible declarations invalidate accepted maps. Notification-only
  paths stay independent of publication.
- Base defaults, constant overrides and dynamic batches publish changed
  names. Empty deltas do nothing. Clear resolves inheritance per layout.
  An unresolved active field replaces the set to discard stale values.
  Texture resource changes keep the existing recache path.

Removed `EMaterialRenderDirtyFlags`, `MarkRenderDataDirty`,
`PublishMaterialRenderProxyState`, `PublishCompilationResources`,
`SubmitMaterialProxyUpdates`, `bHasClear` and the context's
`GetUpdatedMaterials`, `AddMaterial` and `AddMaterialInstance` methods.
Engine, Sandbox and RoadWeaver have no remaining callers.

A temporary trace of the two pinned layouts recorded one field write for
Set and two for Clear plus Set. Neither batch entered resource maintenance,
declaration compatibility checks, effective property refresh or map
publication. Per-key resource lookup and input validation remain. The
trace was removed. No timing claim is made.

### Stage 0–3 validation

Win64 Debug passed the Editor all build, 19 threaded targets including
Sandbox and RoadWeaver (`Build/Dispatch3.xml`), and the material draw,
static mesh preparation and asset reload Vulkan targets in inline mode
(`Build/Dispatch3Inline.xml`). Both Game preparation and draw targets
passed using the fresh `Build/Dispatch3Corpus` cook
(`Build/Dispatch3Game.xml`). The focused trace run used
`Build/Dispatch3Trace.xml`. Metal was not exercised.

## Goal

Choose the operation once where its cause is known. Send only the data
needed to perform it. Keep one render-thread implementation per operation.

| Event | Owner and required work | Work to exclude |
|---|---|---|
| Program accepted, lost or rejected, pipeline policy or parent changes | Structural update resolves effective resources, retires affected scene commands, installs resource and full values | Per-field replay or a second structural decision on the proxy |
| First acquisition or default configuration switch | Initialize the selected entry from its current resource, including a pending or absent map | Compilation demand, reparenting or retargeting a pinned preview |
| Ordinary Set or effective Clear | Resolve changed fields for each affected proxy, then invalidate evaluated values | Resource enumeration, declaration scan, map publication or program installation |
| Full value rebind with unchanged program | Rebuild effective values once per selected layout and replace the parameter set | Treating an empty delta as a rebind or structural change |
| Same texture publishes a new resource or sampler | Recache effective users once per texture batch in command order | Rebinding asset pointers or reinstalling a program |
| Reload replaces an asset object | Refresh dependencies and bindings before the old borrow ends. Escalate only a changed program or policy | Reusing a retired pointer or treating replacement as sampler-only |

A value change can still affect depth eligibility. Retire the affected
draw lists when classification changes. Preserve conservative occlusion
invalidation for uncertain coverage. Keep the existing package, shader,
RHI and scene ownership contracts. Do not add a replacement dirty enum,
update descriptor, virtual dispatcher, cache generation or global registry.

### UE reference points

Use the following locations under UE `Engine/Source/Runtime/Engine/Private/Materials`.

- `MaterialInstance.cpp` lines 535, 608 and 915 separate initialization
  from a named parameter write followed by Uniform recaching. Keep Durin's
  indexed fields and effective inherited values.
- `MaterialShared.cpp` lines 5007–5137 coordinate structural changes.
  Adopt the ordering and batching that Durin needs. Audit each option
  against actual Durin consumers.
- `MaterialRenderProxy.cpp` lines 651–757 separate deferred demand,
  invalidation, buffer recreation and published map identity. Durin also
  evaluates CPU records before a GPU publication can occur.

## Implementation Stages

### Stage 0: Establish dispatch boundaries and remove test-only context access

- [x] Trace callers across Engine, Sandbox and RoadWeaver. Classify graph
  edits, value-only defaults, parent changes, pipeline overrides, compilation
  completion and failure, post-load, reload, pre-start edits and GC owner
  refresh against the table. Identify any standalone pipeline change or
  private loading root before collapsing flags.
- [x] In `MaterialRenderProxyTests.cpp`, replace inspection of the context's
  set with observable parent-before-child publication, one scene revision
  per batch, nested scope and unaffected slot checks. Remove
  `GetUpdatedMaterials()` and migrate the forwarding `AddMaterial()` and
  `AddMaterialInstance()` calls to `AddMaterialInterface()` after confirming
  their callers. Preserve the explicit roots excluded from discovery.
- [x] Characterize initial lookup without preparation, a missing map
  followed by recovery, effective Clear, reparenting and an unchanged
  override. Reuse existing coverage. Add failing regressions with their
  fixes. Use targeted traces or breakpoints for traversal evidence without
  adding production counters.

Exit when each production caller has an assigned operation and tests no
longer prescribe the context's container or overloads.

### Stage 1: Split structural and parameter dispatch at the source

Depends on Stage 0. Prioritize `MaterialInterface.cpp`,
`MaterialProgramPreparation.cpp` and `MaterialUpdateContext.cpp`.

- [x] Migrate `Material.cpp`, `MaterialExpressionOwner.cpp`, instances,
  compile lifecycle and reload callers to explicit structural, full-value
  or changed-field operations. Preserve notification-only paths. Keep
  parameter rebinding and PSO handling specific to real parent changes.
- [x] Remove the forwarding `PublishMaterialRenderProxyState` and the
  generic `MarkRenderDataDirty` dispatcher as callers migrate. Collapse
  `ShaderMap`, `PipelineState` and `AllRenderState` into structural work.
  Remove `ParentChain`, `DynamicParameters` and `None` as routing signals,
  then delete `EMaterialRenderDirtyFlags` and its flag operators.
- [x] Replace the mixed responsibilities of `PublishCompilationResources`
  and `SubmitMaterialProxyUpdates`. Remove nullable `FMaterialUpdateContext*`
  as a mode selector. Keep scoped object discovery and explicit structural
  batching. Share entry selection and complete parameter construction
  between first installation and batched installation.
- [x] Keep lazy acquisition, backend admission and the last published
  configuration. An unpublished entry or configuration switch needs its
  current program installed before any delta. Preserve pinned identity,
  owner shutdown rejection and the pre-render-thread GC cleanup path.

Exit when structural classification occurs once. Installing a changed
program with new values emits one coherent installation per proxy.
Notification runs after all affected owners have been updated.

### Stage 2: Remove compilation maintenance from value changes

Depends on Stage 1. Keep compatibility checks at the boundaries identified
in Stage 0 until their coverage is proven.

- [x] Move `HasCompatibleParameters` checks to program acceptance, load,
  declaration or domain changes, reparenting and relevant reloads.
  Distinguish declaration edits currently labeled dynamic from ordinary
  value changes. Retain rejection diagnostics and invalidation of a
  previously accepted incompatible program.
- [x] Route valid writes to published entries on the active backend.
  Resolve the field in its own map. Keep inherited programs and distinct
  drawing resources for pipeline overrides. Missing programs must recover
  the latest values on installation without a compile or a reinstall on
  each edit.
- [x] Verify scalar and texture writes on a dynamic instance, an owner
  with multiple prepared configurations and a child sharing its parent's
  program. Check that an overridden child keeps its evaluated record.
  Confirm via a focused trace that ordinary writes avoid the loop over
  `CompilationState.Resources`, `HasCompatibleParameters`,
  `RefreshEffectiveProperties` and `PublishShaderMap`.

Exit when a value edit leaves program identity, readiness and compatible
draw bindings intact. An incompatible declaration still retires stale
data and recovers after a valid compile.

### Stage 3: Make full replacement and sparse updates explicit

Depends on Stage 2. Start in `MaterialInstance.cpp` and the parameter
publication code in `MaterialInterface.cpp`.

- [x] Remove the empty `ChangedParameters` span as a protocol for full
  replacement or `RefreshParameterBindings`. Empty deltas do nothing.
  Explicitly request full rebinding for declaration repair, reload and
  other proven full-set consumers.
- [x] Delete `bHasClear`. Record only changed local entries after successful
  validation. For an actual removal resolve the inherited or default value
  per applicable field. Skip absent fields. Handle a genuinely unresolved
  active field explicitly so old values cannot survive silently. Preserve
  orphan removal and external texture bindings.
- [x] Preserve atomic validation and rollback. Test mixed Set, identical
  Set, missing Clear and effective Clear, duplicate selectors, type errors,
  inherited overrides and pinned layouts with different active fields.
  Check one notification for a changed batch and none for rejection or
  no change. Keep CPU override changes even when the effective value
  stays equal.

Exit when a no-op Clear cannot widen a batch and clearing a real override
restores the correct binding without unrelated full-set work.

### Stage 4: Unify render-thread installation and parameter writes

Depends on Stage 3. Work in `MaterialRenderProxy.cpp`,
`MaterialParameterTypes.cpp` and `MaterialRenderRepresentation.cpp`.

- [x] Keep one structural installation body. Direct and batched callers
  must retire affected commands before replacing resources and avoid
  repeated scene invalidation. Compare distinct resources sharing a map
  and a single resource whose map changed in place. Preserve effective
  pipeline properties and compiling state in the decision.
- [x] Remove the duplicate full-set comparison and mutation from
  `SetMaterial_RenderThread` and `UpdateParameters_GameThread`. Retire
  the resource-equivalence shortcut only after compatible switches retain
  draw commands and occlusion history. Otherwise document the specific
  switch requiring it and reuse the same parameter replacement body.
- [x] Locate a sparse field once for comparison and mutation. Preserve
  old-depth observation before writing. Share numeric type and float
  representability checks with the indexed writer. Pass the selected field
  to the occlusion check instead of looking up its map and index again.
- [x] Check opaque numeric changes, masked coverage, WPO, missing or
  compiling maps, fallback, NaN and float overflow. Remove
  `bHasValidatedOpaqueDepth` only if existing facts prove equivalent safety
  without forcing eager evaluation. Preserve ordered reads between writes.

Exit when program installation and parameter mutation have separate,
single implementations and identical behavior across delivery paths.

### Stage 5: Narrow Uniform invalidation and cache checks

Depends on Stage 4. Keep the distinctions used by CPU readers, draw
recording and deferred publication.

- [x] Remove the public `RecreateUniformBuffer` switch and redundant
  invalidation forwarding where only tests request forced recreation.
  Migrate mesh-pass and Vulkan tests to real layout transitions and
  explicit RHI release. Ordinary invalidation clears evaluated data and
  published map validity. Installation decides layout compatibility.
- [x] In `UpdateDeferredCachedUniformExpressions`, select the material
  and map once per request and reuse them through evaluation and
  publication. Keep map completeness for drawing, independent CPU
  evaluation, the RDG wait and publication outside render passes.
- [x] Preserve `IsEvaluatedFor`, `IsUpToDate` and `RequiresNewBuffer`
  semantics. Keep `PublishedLayout` while invalidating CPU data can erase
  the only other layout evidence. Keep prior demand independent of queue
  membership. Avoid a single dirty bit or a second owner registry.
- [x] Cover a drained request without a map, a later valid install,
  invalidation during a drain, owner release, RHI recreation, same-layout
  reinstall after CPU invalidation and a changed layout. Verify retained
  old and new draws, texture and sampler bindings and logical buffer reuse.

Exit when normal callers never choose buffer recreation and deferred work
cannot lose demand or resurrect a released owner.

### Stage 6: Retire unused context options and verify the final path

Depends on Stages 1–5. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows. Reuse evidence covering unchanged
inputs and record the exact remaining exceptions.

- [x] Recheck all context construction, including default arguments and
  optional emplacement. Current production sites select
  `SkipRecacheStaticPermutations`. If confirmed, encode that behavior
  directly and remove the inverse branch only after locating the owner
  of static permutation scheduling. Verify a real static override edit.
- [x] Remove unused `ReregisterComponents`, `RecreateRenderStates`,
  `SyncWithRenderingThread`, `SkipUpdateStaticDrawLists` and the default
  option mask with their global scans, waits and test-only scenarios.
  Retain any option with a demonstrated production requirement and name
  the caller. Preserve backend isolation, scene-local retirement, private
  roots, parent ordering and component PSO refresh.
- [x] Search Engine, Sandbox and RoadWeaver for retired APIs and flags.
  Validate material runtime, compile lifecycle, reload, editor preview,
  static meshes, scene contracts and affected project consumers. Build
  Editor all if shared ABI changes prevent bounded consumer coverage.
- [x] Run ordered material and static mesh draws in threaded and inline
  Vulkan, including depth changes and compatible versus incompatible
  layouts. Cover texture completion, rejected package reload, incremental
  GC and bounded startup and shutdown. Verify Game preparation and draws
  with a fresh material cook when runtime or cooked inputs changed.
- [x] Update [Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md#renderer-boundary)
  and affected [resource lifecycle](../../../Runtime/Rendering/Pipeline/RenderResourceLifecycle.md)
  and [texture](../../../Runtime/Assets/Families/TextureSystem.md) guidance.
  Record revision, inputs, reports, deleted contracts, retained exceptions
  and backend gaps in Current Status. Require samples for performance claims.

Exit with operation-specific dispatch, no compatibility wrappers for
retired APIs and passing evidence for the final relevant inputs.

# UE Object Pointer and GC Reference Cleanup Plan

Summary: Simplify object resolution and GC traversal, then evaluate the lifetime contracts needed for UE-style object indexing and strong counts.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

Stage 4 shipped in `f0ee8f0b5`. Stage 5 recommends replacing both tables
after migrating the affected lifetime contracts. The
[follow-up plan](UEObjectIndexAndStrongReferenceAlignment.md) owns those changes.
Stage numbers follow the
[material lifetime handoff](UEMaterialProxyLifetimeCleanup.md#stage-3-verify-the-rendering-handoff)
to preserve references to the original work.

## Goal

Keep the [object lifetime contract](../../../Runtime/ObjectSystem/GarbageCollection.md#lifecycle-api)
stable during Stage 4. Compare UE 5.8 behavior before deciding whether
contract changes justify a storage migration in a separate plan.

## Implementation Stages

### Stage 4: Remove redundant pointer and collector work

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

- [x] Let `FObjectKey::ResolveObjectPtr()` own game-thread, generation and
  pending-kill checks. Remove duplicate checks in strong acquisition, reads,
  root enumeration and weak access where no callback intervenes. Preserve
  validation of untrusted raw addresses and exact inspection of retained garbage.
- [x] Audit `ResolveObjectKey()`, `IsObjectKeyNull()` and repeated typed
  conversions. Remove pure forwarding where callers can use the underlying
  operation. Keep forward declarations and pointer adjustment correct.
- [x] Use mutable traversal for writable array elements and map values.
  Audit generated and native adapters before removing const traversal
  fallbacks. Check struct keys containing references separately from direct
  object keys. Preserve supported layouts and test removal without mutating
  hashed keys in place. Remove `FKeyCollector` and detached key copies only
  if the remaining supported schemas make them unnecessary.
- [x] Search Engine and Sandbox source, generated output and
  tests for shared API consumers. Cover CoreObjectTests,
  CoreObjectReplacementTests, CoreTransactionContractTests, EditorObjectTests,
  package persistence, reload and affected project targets. Use the Editor
  all build for foundational header or ABI changes.

Exit with one owner for each surviving check, passing stale-generation,
forced-GC, undo and replacement cases, and updated
[GC](../../../Runtime/ObjectSystem/GarbageCollection.md) and
[transaction](../../../Runtime/ObjectSystem/Transactions.md) guidance as needed.

#### Pointer validation on 2026-12-22

Win64 Debug DurinEditor at `3c1db7082` plus this pointer change passed
CoreObjectTests, CoreObjectReplacementTests, CoreTransactionContractTests,
EditorObjectTests, PackagePersistenceTests and AssetPackageReloadTests.
`StrongReleaseAfterForcedPurgePreservesNewOwner` checks logical invalidation,
failed acquisition, physical removal and independent release of a later owner.
This slice changed no public headers or ABI.

#### Stage 4 acceptance on 2026-12-22

At `8735237e5` plus this migration, Engine and Sandbox source, tests and
generated code have no remaining forwarding calls. Pointer wrappers and
reflection share the same conversions. Transactions still resolve retained
garbage by exact generation during collection.

Generated vector and map adapters supply mutable traversal. The const-only
test adapters exercise property iteration outside the GC schema. DHT rejects
direct object keys, but reflected struct keys can contain references. Keep
`FKeyCollector` and detached removal. The new forced collection case removes
two entries while retaining a null key and clearing a surviving entry's value.

Win64 Debug DurinEditor `all` passed. All 18 ordinary targets passed in
`Build/.agent-state/logs/20261222-224716-179271-44720-ctest.log`. These include
the six pointer validation targets above, CorePropertyValueSnapshotTests,
EditorOperationTests, MaterialRuntimeTests, StaticMeshTests, TextureTests,
WorldTests, SandboxGameplayTests, StaticMeshSceneVulkanTests,
SceneImportVulkanTests, MeshPSOPrecacheVulkanTests, MaterialRenderingVulkanTests
and StaticMeshRenderPreparationVulkanTests. DirectionalShadowBaselineVulkanTests,
GBufferQualificationTests and StaticMeshRenderPreparationQualificationTests
compiled. The migration changed no GPU behavior and made no timing claims.

### Stage 5: Decide whether object indexing needs separate work

Depends on Stage 4. This is a decision only.

UE 5.8's global `IsValid` reads object flags and `FUObjectArray::IsValid`
reads `InternalIndex`. Both require readable storage. An address lookup
alone cannot distinguish two generations at the same address.

UE's `TStrongObjectPtr::IsValid` tests for a non-null pointer. GC includes
positive reference counts in its roots and `FreeUObjectIndex` requires a
zero count outside exit purge. Assess physical retention separately from
whether Durin's `Get()` should still reject garbage immediately. Account for
replacement marking the old object before releasing its last pin.

- [x] Compare UE's `UObjectBase::InternalIndex` and `FUObjectItem` reference
  count with Durin's `ObjectToSlot` and native strong-reference table.
  Identify callers checking an address without dereferencing it, surviving
  strong owners after forced deletion, exact replacement counts, slot reuse
  and same-address reconstruction.
- [x] Evaluate two independent contract changes. Identify which raw pointer
  callers can guarantee live storage and which delayed accesses would need
  generation keys before removing address lookup. Compare keeping storage until the last
  strong release with today's forced purge, including manual roots, hierarchy
  teardown, replacement, shutdown and potential retention cycles.
- [x] Record the measured cost or concrete maintenance problem for each
  proposed change. Keep the existing representation unless a simpler design
  preserves the required behaviors or has an explicit migration for affected
  callers and tests. Put justified storage changes in separate work.

Exit with a keep or change decision for each table and final validation
evidence. No object layout or reference-count migration is required here.

#### Decisions at `f0ee8f0b5` on 2026-12-22

**Change the address index.** UE 5.8 `UObjectArray.h` reads the embedded
index in `ObjectToIndex`. Durin maintains a reverse map on insertion and
detachment, then queries it for key capture, Outer changes and swap removal
even when the slot or a live object is already available. Use an invalid
index before registration and after detachment. Check slot ownership on
registered objects. Keep generation checks for deferred access.

Engine and Sandbox have 13 direct `GDObjectArray.Contains` calls in production
and 46 in tests. These counts exclude indirect users such as `IsValid` and
key construction. `SetOuterPrivate` has live storage during construction.
`DLevel::ContainsActor`, `DWorld::DestroyActor` and the GC worklist need
lifetime proofs or keys at the boundary. Class-default and material tests
query freed addresses. Capture keys before collection and inspect the exact
generation after it. UE's `StaticAllocateObject` preserves the old index and
serial on overwrite. Durin's `DetachForOverwrite` does likewise on success,
while a throwing constructor releases the slot and advances the generation.

**Move native counts into slots.** The independent hash table allocates on
first ownership, requires separate root enumeration and can outlive its slot.
Use the existing root scan and preserve exact counts for referencer reporting,
replacement admission and the one remaining retirement pin. Follow UE 5.8
`GarbageCollection.cpp` root processing and the `UObjectArray.cpp` free guard.
Do not allow normal destruction or reuse with outstanding owners. Preserve
game-thread ownership until a separate requirement justifies atomic counts.

Changing the count alone would break forced deletion. Current strong reads
hide garbage and GC can free it before `Reset()`. A retained child also
needs valid Outer storage because the current marker skips garbage Outers.
Migrate owners and forced-purge tests before changing those guarantees.
Keep exact history access independent of ordinary validity. UE rejects
manual roots in `MarkAsGarbage` and allows an exit-purge exception. Durin's
preview and engine exit paths already unroot before marking. Verify all
remaining owners and drain pins while their modules can still destroy them.

This decision uses maintenance evidence from source inspection. No speedup
was measured. The Stage 4 receipts apply unchanged because Stage 5 edits
only documentation.

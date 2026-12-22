# UE Object Pointer and GC Reference Cleanup Plan

Summary: Simplify object resolution and GC traversal, then evaluate the lifetime contracts needed for UE-style object indexing and strong counts.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

Stage 4 is in progress. Stage numbers follow the
[material lifetime handoff](Archive/2026-12/UEMaterialProxyLifetimeCleanup.md#stage-3-verify-the-rendering-handoff)
to preserve references to the original work.

## Goal

Keep the [object lifetime contract](../Runtime/ObjectSystem/GarbageCollection.md#lifecycle-api)
stable during Stage 4. Compare UE 5.8 behavior before deciding whether
contract changes justify a storage migration in a separate plan.

## Implementation Stages

### Stage 4: Remove redundant pointer and collector work

Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows.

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
- [ ] Search Engine and Sandbox source, generated output and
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
- [ ] Evaluate two independent contract changes. Identify which raw pointer
  callers can guarantee live storage and migrate delayed access to generation
  keys before removing address lookup. Compare keeping storage until the last
  strong release with today's forced purge, including manual roots, hierarchy
  teardown, replacement, shutdown and potential retention cycles.
- [ ] Record the measured cost or concrete maintenance problem for each
  proposed change. Keep the existing representation unless a simpler design
  preserves those behaviors. Put justified storage changes in separate work.

Exit with a keep or change decision for each table and final validation
evidence. No object layout or reference-count migration is required here.

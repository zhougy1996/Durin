# UE Object Index and Strong Reference Alignment Plan

Summary: Replace address lookup and native strong-reference tables with object indices and slot counts after migrating their lifetime contracts.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

Stage 0 is open. The [Stage 5 decisions](UEObjectPointerAndGCReferenceCleanup.md#stage-5-decide-whether-object-indexing-needs-separate-work)
select the direction. The [current GC contract](../Runtime/ObjectSystem/GarbageCollection.md)
still applies until each migration lands.

## Goal

Follow UE 5.8 object indexing and strong ownership while protecting delayed
access, undo, replacement and shutdown. Keep each migration independently
testable. Follow the [build](../Agents/BuildAndRun.md) and
[test](../Agents/Testing.md) workflows.

## Implementation Stages

### Stage 0: Migrate stale address callers

- [ ] Trace Engine and Sandbox callers of membership, raw validity, root
  operations, key capture and delayed destruction. Require readable storage
  for raw operations. Capture keys before GC, callbacks or queued work.
- [ ] Replace post-purge address assertions with exact generation checks.
  Test actor removal, class defaults, materials, undo and stale slot reuse.
  Keep the reverse map until every remaining raw caller has a lifetime proof.

### Stage 1: Store the slot index on DObject

Depends on Stage 0.

- [ ] Replace `ObjectToSlot` with an invalid-by-default index. Verify slot
  ownership, registration, detachment, bucket swaps and failed construction.
  Preserve index and serial on successful overwrite. Advance serial on release.
- [ ] Verify reconstruction, GC, replacement, transactions, persistence and
  reload. Build Editor `all` for the base layout change and test affected
  Engine and Sandbox consumers. Update the object registry contract.

### Stage 2: Make strong owners prevent physical destruction

Depends on Stage 1. Establish retention using existing counts first.

- [ ] Prevent normal destruction while pinned. Preserve the required Outer
  chain through hierarchy deletion. Keep weak reads invalid after marking.
  Migrate strong callers that rely on implicit nulling to explicit logical
  validity checks before adopting UE's non-null strong access semantics.
- [ ] Unroot before marking. Release preview, import, World and module pins
  before teardown. Prove cycles are broken without relying on destructors
  of pinned objects. Reject pinned overwrite before destruction. Check late
  acquisitions and constructor failure. Keep transaction retention separate.
- [ ] Replace the forced-purge expectation with a retained-allocation check
  followed by final release, collection and reuse. Verify copies, moves,
  hierarchy deletion, undo, reload and shutdown. Preserve replacement's
  final pin until marking completes.

### Stage 3: Move counts into slots

Depends on Stage 2.

- [ ] Integrate counts into the root scan. Remove the separate strong table
  and enumeration. Guard release against underflow and slot reuse. Verify
  exact ownership claims, exclusions and the final retirement pin.
- [ ] Repeat affected Stage 1 and 2 coverage, including a bounded normal
  shutdown. Build Editor `all` for shared layout changes, update GC and
  transaction contracts and record results for the final inputs.

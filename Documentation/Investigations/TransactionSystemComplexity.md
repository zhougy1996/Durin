# Transaction System Complexity

**Status:** Open

**Last reviewed:** 2026-12-02

## Scope And Verdict

This is a static review of the editor transaction system across Core, CoreDObject,
Engine and DurinEd, compared against the locally installed UE 5.8 sources under
`E:\Programs\Epic Games\UE_5.8\Engine\Source` — UnrealEd `Transactor.h`,
`TransBuffer.h`, `EditorTransaction.cpp`, `ScopedTransaction.*`, and CoreUObject
`ITransaction.h`, `TransactionCommon.*`, `TransactionObjectEvent.*`.

No build or test run backs this review. Every behavioural statement is derived
from source and from test names; no claim here is a measured result.

The system is **3,027 production lines** across 21 files, with **7,160 lines** of
transaction tests across 11 files. The production figure is roughly half of what
UE 5.8 spends on the equivalent surfaces, but the complexity is distributed
differently. UE carries complexity where *features* live: array records, BSP
surface rebuilds, historic diffs, archetype-cached structural diffing. Durin
carries complexity where *invariants* live:

1. the history state machine and its re-entrancy protocol — **highest risk**;
2. a self-owned transaction serialization format whose diff is computed over
   bytes rather than over structure — **highest cost per capture**;
3. allocation accounting duplicated across nine implementations to make a byte
   budget executable;
4. a persistent-object identity that must survive CDO and default-subobject
   reconstruction.

Findings 1 and 2 are the two that resist local reasoning. The rest are bounded,
and each is measured below. The test-to-production ratio of 2.4 is the clearest
available proxy for finding 1: [TransactionHistoryTests.cpp](../../Engine/Tests/Native/EngineTests/Private/Editor/TransactionHistoryTests.cpp)
alone is 3,291 lines carrying 117 cases against a 1,071-line
[Transactor.cpp](../../Engine/Source/Editor/DurinEd/Private/Transactions/Transactor.cpp).

Two things are explicitly **not** problems and should not be simplified away.
The custom serialization format exists because Durin's reflection layer publishes
serialized bytes rather than a parseable diffable tree, so a structural diff is
unavailable. The four-field identity chain exists because the object table
permits duplicate names and template reconstruction, which `FName`-only chains
cannot disambiguate. Both are forced by lower layers; reducing either requires
changing the reflection or object-table substrate first.

The one structural gap is not in the source. Deliberate divergences from UE are
implemented but nowhere recorded, so "align with UE" cannot currently distinguish
contract alignment from copying a UE defect. This is the cheapest item to fix and
it protects every other finding in this document.

## Code Map

| Layer | File | Lines |
| --- | --- | --- |
| Runtime contracts | [`ITransaction.h`](../../Engine/Source/Runtime/Core/Public/Misc/ITransaction.h), [`Transaction.h`](../../Engine/Source/Runtime/Core/Public/Misc/Transaction.h) | 90 |
| Runtime serialization | [`TransactionSerialization.cpp`](../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionSerialization.cpp) | 458 |
| Runtime diff | [`TransactionDiff.cpp`](../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionDiff.cpp) | 147 |
| Object identity | [`TransactionObjectReference.cpp`](../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionObjectReference.cpp) | 182 |
| Editor transactor | [`Transactor.cpp`](../../Engine/Source/Editor/DurinEd/Private/Transactions/Transactor.cpp) | 1,071 |
| Editor records | [`TransactionObjectRecord.cpp`](../../Engine/Source/Editor/DurinEd/Private/Transactions/TransactionObjectRecord.cpp) | 252 |
| Runtime annotations | [`TransactionAnnotations.cpp`](../../Engine/Source/Runtime/Engine/Private/Engine/TransactionAnnotations.cpp) | 125 |

Owning contracts are the [editor transactor core](../Editor/Architecture/Transactions/Transactors.md),
the [transaction record foundation](../Editor/Architecture/Transactions/TransactionRecords.md),
and the [runtime transaction contracts](../Runtime/ObjectSystem/Transactions.md).

Tests: `TransactionHistoryTests` 3,291, `ReflectedPropertyTransactionTests` 753,
`TransactionReinstancingTests` 624, `TransactionAnnotationTests` 475,
`TransactionSerializationTests` 465, `TransactionObjectEventTests` 404,
`TransactionRecordTests` 251, `TransactionArrayTests` 174,
`TransactionContractTests` 93.

## Structural Comparison With UE 5.8

| Responsibility | UE 5.8 | Durin | Divergence |
| --- | --- | --- | --- |
| Abstract transactor | `UTransactor`, fully pure virtual | `DTransactor`, fully pure virtual | Equivalent |
| History buffer | `UndoBuffer` + `UndoCount`, dev-only `CheckState()` | `History` + `Cursor`, nine access predicates | Durin replaces inverted arithmetic with an explicit cursor and adds gates |
| Single transaction | `Records` + `ObjectRecordsMap` + `PackageRecordMap` + member `ChangedObjects` | `Records` + `ObjectRecordsMap` + `PackageRecords` + local changed objects | Durin removes the member-lifetime hazard |
| Object record | one struct, 15 fields, 10 of them array-specific | `FWholeObjectData` variant, no array fields | Durin removes dead payload |
| Scope | `FScopedTransaction`, 88 lines | `FScopedTransaction` plus a thread-local editor context | Durin adds a third owner indirection |
| Object identity | root plus `TArray<FName,4>` chain | `Root` plus `Handle` plus `{Name, Class, bClassDefault, bDefaultSubobject}` chain | Durin is one order more expressive |
| Capture format | reuse UObject serialization, structural diff | self-owned schema, tagged ranges, reference index table | Durin owns a format |
| Size accounting | `DataSize()` = payload bytes + change size | nine `TryGetAllocatedSize` implementations | Durin owns precise accounting |
| Failure handling | `ensure` and continue | `std::expected`, exceptions, and terminating faults | Durin is strictly harsher |

## Verified Findings

Ranked by maintenance risk. Each finding states its evidence, its observable
impact, and a candidate direction. Candidate directions are **not selected**;
none is validated.

### F1 — The history state machine and its re-entrancy protocol (highest)

`DTransBuffer` answers "may I write history now" with nine predicates and two
selectors in `Transactor.cpp` lines 306–324 and `Transactor.h` lines 273–278:

```text
CanTransact              Transactor.h:273
CanWriteHistory          Transactor.cpp:306
AreHistoryWritesBlocked  Transactor.cpp:307
GetRecordingTransaction  Transactor.cpp:312   (selector)
IsRecordingTransaction   Transactor.cpp:316   (selector)
IsHistoryIdle            Transactor.cpp:321
CanAccessReplayHistory   Transactor.cpp:322
CanInspectReplayHistory  Transactor.cpp:323
CanAppendRecord          Transactor.cpp:235   (on FTransaction)
IsBusy                   Transactor.h:151     (on FTransaction)
```

These are not composed. `CanInspectReplayHistory()` re-lists its conditions
instead of reusing the two predicates beside it, and it is neither a superset nor
a subset of `CanAccessReplayHistory()`: it tolerates `GIsTransacting` but excludes
`CurrentTransaction`. A reader deciding "is it safe to read history here" must
therefore hold the whole lattice in mind, together with roughly twenty state
variables spread over four scopes:

- process: `GUndo`, `GIsTransacting`, the thread-local `TransactionEditor` pair,
  `GEditor`;
- buffer: `bHistoryReadOnly`, `bTraversingHistory`, `ActiveCount`,
  `CurrentTransaction`, `Cursor`, `PreviousUndoCount`, `PreviousUndoBarriers`,
  `RemovedTransactions`;
- transaction: `Activity` (three states), `bFinalized`, `bNotifyingPreFinalize`,
  `OperationId`, `bUndoNext`;
- host: `CanReplayTransactions()` and `CanTransact()`.

UE needs about eleven for the same responsibilities.

The predicates exist because the UE contract genuinely permits mutation during
notification. UE 5.8 invites listeners to "temporarily open new transactions"
inside `PreTransactionFinalized` but does not defend against them; `End()` calls
`--ActiveCount`, `Finalize()`, and `EndOperation()` immediately after that
broadcast with no recheck (`EditorTransaction.cpp` lines 1312–1330). Durin
therefore rechecks identity after every broadcast — see `End()` at
`Transactor.cpp` lines 744–787 and the `IsRecordingTransaction(Id)` guards — and
marks entries busy before release so that destructors cannot observe a mutated
queue (`RestorePreviousHistory()` at lines 808–828).

Impact: this is the single largest source of subtle defects, and the protocol is
implicit. Nothing in the type system stops a new broadcast site from omitting the
recheck. The 117-case history suite is the only enforcement.

Candidate direction: collapse the lattice into one explicitly enumerated access
state computed once, and make every predicate read it. Two conditions that today
differ by a single term could no longer drift apart silently.

### F2 — Self-owned serialization and byte-level diffing (highest cost)

UE derives a changed-property list from a structural diff of a parsed diffable
object, cached against an archetype. Durin serializes to bytes and projects the
same list out of byte ranges, which requires compensating machinery that UE does
not need.

Three costs are visible in [`TransactionDiff.cpp`](../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionDiff.cpp):

1. **Reference-index normalization** (lines 34–58). Each capture has its own
   reference table, so indices are not comparable. `Normalize()` copies the whole
   payload into a scratch buffer and rewrites every reference index into a shared
   index space, including an explicit native-endianness branch:
   `if constexpr (std::endian::native != std::endian::little) Common = std::byteswap(Common);`
2. **Native-byte projection** (lines 132–141). `NativeBytes()` allocates a third
   buffer to extract non-reflected bytes from the reflected ranges, because a
   shifted offset must not be mistaken for a non-property change.
3. **Field identity by tuple** (lines 27–32). Fields are matched by
   `(DeclaringType, Name, bReflected)` through a linear `find_if` per field.

A single `Finalize` therefore costs, per object record: two full serializations,
two to four whole-payload copies, and one linear field scan per field. The output
of all of it is a `std::vector<FName>` of changed property names.

The archive layer adds a similar shape: `FTransactionArchive` in
`TransactionSerialization.cpp` lines 107–172 carries schema writing, exclusion,
frozen-policy validation, and generated-reference filtering in one class, and
property selection is applied twice — once to bound the schema in the constructor
and again to omit values in `FSerializedObjectDataWriter::OnResolvePropertySaveValue`.
Both are correct; neither is self-evident.

Impact: replay correctness depends on a byte-comparison being semantically
equivalent to a property comparison. Any new archive capability that changes byte
layout without changing field ranges silently corrupts `ChangedProperties`.

Candidate direction: keep the format, but treat the field-range table as the
single authority and assert `schema == field ranges cover payload` once at capture
time rather than relying on diff-time overlap checks. A cached structural skeleton
per class would also remove the per-field linear scan.

### F3 — Nine implementations of allocation accounting (high)

UE computes history size in five lines from payload bytes plus change size. Durin
enforces a byte budget precisely, which requires allocation accounting at every
layer:

| Accounting site | Object |
| --- | --- |
| `FTransaction::TryGetOwnedSize` (`Transactor.cpp` 543–572) | transaction, index buckets, packages |
| `FObjectRecord::TryGetAllocatedSize` | variant branch |
| `FWholeObjectData::TryGetAllocatedSize` | three snapshots plus delta |
| `FSerializedObject::TryGetAllocatedSize` | observation plus annotation |
| `FDiffableObject::TryGetAllocatedSize` | identity, context, tagged ranges |
| `TryGetSerializedAllocationSize` (`TransactionSerialization.cpp` 444–469) | schema, versions, offsets |
| `FPersistentObjectRef::GetAllocatedSize` | hierarchy capacity |
| `FTransactionObjectReferenceSet::TryGetAllocatedSize` | unused |
| `FActorTransactionAnnotation::GetAllocatedSize` | instance-data caches |

Each site repeats manual multiplication, overflow guards, and a `false` return.
Three consequences follow:

- `Begin()` rejects a transaction when accounting overflows (`Transactor.cpp`
  line 679), turning a measurement problem into a user-visible failure;
- `GetUndoSize()` uses `SIZE_MAX` as a "not measurable" sentinel
  (`Transactor.cpp` 1053–1070), so callers must distinguish the sentinel;
- `bTraversingHistory` exists partly to stop reentrant measurement, which adds a
  state variable to F1's lattice.

Also relevant: `DTransBuffer::SetMemoryBudget` has no production caller. Only
tests and `FTransBufferTestAccess` drive it, so the budget-trimming path in
`Begin()` never executes in the shipped editor. This materially lowers the cost
of changing the accounting model.

Candidate direction: store a finalized `OwnedBytes` on `FTransaction` once, and
have `GetUndoSize()` and the budget walk read the field. Begin becomes linear in
history length instead of walking the whole record tree.

### F4 — Persistent object identity (medium)

`FPersistentObjectRef` (`TransactionObjectReference.cpp` 25–110) holds three
pieces of state — `Root`, a mutable `Handle` leaf cache, and a `Hierarchy` of
`{Name, Class, bClassDefault, bDefaultSubobject}` — and exposes two resolution
semantics: `Get()` retains a garbage root until destruction begins, while
`Resolve()` must succeed and clears the cache when it does not. Choosing the wrong
one is a silent behavioural change, and both are used on hot paths (`GetTarget()`
runs through `Finalize`, `Apply` and collector traversal).

Resolution falls back to a linear scan of the entire object table
(`GDObjectArray.GetObjectsWithOuter(..., IncludeObjectScope::IncludeTemplates)`)
and detects ambiguity by returning null when two candidates match (lines 88–99).
`GetHash()` walks the hierarchy on every use, and `GetKey()` can trigger resolution
inside a lookup.

Impact: correctness now depends on the object table's ability to answer a
name-plus-class query unambiguously, which is a stronger requirement than the UE
`FName` chain imposes.

Candidate direction: no change recommended for now. Document the `Get()` versus
`Resolve()` contract at the declaration, since it is currently only expressed by
the call site choice.

### F5 — Three error models and terminating faults (medium)

`std::expected`, exceptions, and terminating faults coexist:

| Mechanism | Used by | Failure result |
| --- | --- | --- |
| `std::expected<T, std::string>` | capture, diff, `BeginOperation` | caller handles |
| `throw std::runtime_error` | `FWholeObjectData::Apply`, `LoadSerializedObject`, annotation observers | caught upstream |
| `TransactionFault()` (`Transactor.cpp` 36–46) | nearly every catch block | `abort()` |

`TransactionFault` routes to `ReportFormattedAssertionFailure`, which is
always-on — unlike `check`, which is `DO_CHECK`-gated — and ends in
`PLATFORM_BREAK(); std::abort();`. Because `Finalize()` funnels into
`NotifyRecords()` and then into `PostTransacted()` and the editor's
`OnObjectTransacted` delegate, **any subscriber that throws terminates the
process**. Tests assert this deliberately: `FinalizedPropertyObserverFaultIsTerminal`,
`PreFinalizeFaultIsTerminal`, `NativeReplayFaultIsTerminal`.

This is the one axis where Durin is the opposite of UE rather than a refinement of
it. UE's `ensure` leaves a damaged-but-running editor; Durin leaves no editor and
no recovery for unsaved work. Either policy is defensible, but the choice is not
written down anywhere, and it is not derivable from the documented contract.

Candidate direction: separate programmer invariants (keep terminating) from
domain-callback failures (report, mark history read-only, return failure), and
record the resulting policy in the owning contract.

### F6 — Package dirty-state tracking (low, inherited)

Structure matches UE: a save-count fence plus per-record `{bWasDirty, SaveCount}`,
flipped during `Apply()` (`Transactor.cpp` 413–424). Durin adds two things.

`FTransactionPackageSaveCounts` (lines 48–89) is a function-local static that
registers raw delegates and prunes entries by GC serial. Its own comment concedes
a hole: "Saves before the first transaction capture cannot fence a retained
record", because `Advance()` only increments keys already present. Correctness of
the fence therefore depends on the order in which packages first enter the map.

`PreparePackageRecords()` (lines 1091–1098) re-derives affected packages and
re-saves them at the outermost `End()`, after `Finalize()` and `IsTransient()`
have each already walked every record. `End()` is consequently three full passes
over the record set; UE performs two.

Impact: low. The failure mode is a stale dirty bit, which is recoverable by the
user, and tests cover the awkward cases (`ReviewSaveDuringRecordingCannotMakeAnOldStateClean`,
`UndoRestoresCapturedDirtyBitAfterUnrecordedEdits`).

### F7 — UE 5.8 defects: repaired, inherited, or open (context, not a defect here)

Ten defects were identified in the UE reference. Durin repaired six, deliberately
diverged on two, and inherited one.

| # | UE 5.8 defect | UE location | Durin status |
| --- | --- | --- | --- |
| 1 | Budget trim removes a history prefix without remapping the undo-barrier stack, which stores absolute cursor indices | `TransBuffer.h` 92–123 versus `EditorTransaction.cpp` 1586 | **Repaired** by `RemapUndoBarriers` (`Transactor.cpp` 983–986) plus `PreviousUndoBarriers` restore |
| 2 | No re-entrancy defence around history-mutating broadcasts, although the contract invites nested transactions | `EditorTransaction.cpp` 1312–1330; `ITransaction.h` enum comment | **Repaired** by `bHistoryReadOnly`, identity rechecks, and busy marking |
| 3 | Invariants vanish in shipping: `ensure(!GIsTransacting)` and `CheckState()` are both `DO_CHECK`-gated | `TransBuffer.h` 74; `EditorTransaction.cpp` 1760–1766 | **Diverged**: all faults terminate in every configuration |
| 4 | `ChangedObjects` is a member, so an interrupted `Apply()` leaves stale entries answering `IsObjectTransacting()` | `Transactor.h` 323 | **Repaired**: local vectors plus `Positions` |
| 5 | Every object record carries ten array-only fields plus three flags | `Transactor.h` 96–137 | **Repaired**: no array records |
| 6 | Historic diff keyed by `GetPathName()`, so renames orphan entries | `EditorTransaction.cpp` 1168 | **Repaired**: feature absent |
| 7 | `Cancel(StartIndex)` logs a warning and then forces `StartIndex = 0` | `EditorTransaction.cpp` 1419–1424 | **Inherited**, documented as the UE scope contract |
| 8 | `IsObjectInTransactionBuffer` is O(history × records) and allocates per iteration, in the public interface | `EditorTransaction.cpp` 1786–1802 | **Repaired**: removed; zero callers |
| 9 | `GenerateDiff()` fabricates a per-record `OperationId` that matches no operation | `EditorTransaction.cpp` 1130 | **Repaired**: feature absent |
| 10 | Admission is inconsistent: `SaveObject` asserts, `SaveArray` silently skips | `EditorTransaction.cpp` 738 | **Repaired**: one admission path |

Where Durin is simpler than UE, independently of the table above: no array
records, no BSP or `UModel` special cases, no `bFlip`/`Inc` direction protocol,
`ChangedObjects` demoted to a local, `Cursor` instead of inverted `UndoCount`
arithmetic, and `FScopedTransaction` reduced to about forty lines closing on
destruction.

### F8 — Dead and test-only surface (low)

- `FTransactionObjectReferenceSet` is declared in
  [`TransactionObjectReference.h`](../../Engine/Source/Runtime/CoreDObject/Public/DObject/TransactionObjectReference.h)
  and implemented in its `.cpp`, and has **no external user** anywhere in the
  repository. It is a UE-shaped idea that was never adopted.
- `FTransaction::GetTransactionObjects()` has no production caller; only
  `ViewportInteractionTests`, `TransactionObjectEventTests`, and
  `MaterialGraphOperationsTests` read it.
- `DTransBuffer::SetMemoryBudget()` has no production caller (see F3).
- `FTransactionContext::HistoryId` has exactly one reader,
  `FScopedTransaction::Bind` (`Transactor.cpp` 607), whose only job is to prevent a
  scope from closing a recording owned by a different buffer.

Impact: dead surface inflates perceived complexity and will be re-adopted by a
future "align with UE" change that mistakes it for a missing feature.

## Deliberate Divergences Without A Record

This is the finding that protects the others, and it is the cheapest to resolve.

The contracts repeatedly anchor to UE — "adopt that public scope contract",
"the baseline for these semantics is UE 5.8.0" — but no document records which UE
behaviours were deliberately *not* copied, or why. Three failures follow directly:

1. A reviewer aligning with UE sees that `RemapUndoBarriers` has no UE
   counterpart and deletes it as redundant. Barriers then point at the wrong
   entries after a budget trim. A test fails, but the change looks like the test
   is wrong, because "UE does not do this".
2. A reviewer prefers UE's `UndoCount` arithmetic and restores it, reintroducing
   the inverted-index hazard that `Cursor` removed.
3. A reviewer completes the interface matrix and re-adds
   `IsObjectInTransactionBuffer`, restoring an O(history × records) public call.

`RemapUndoBarriers` carries no comment at all. `FTransactionObjectReferenceSet`
is the same failure already realized: a structure that exists only because it
looked like it should, and that nobody uses.

Candidate direction: add a divergence table to the
[transactor contract](../Editor/Architecture/Transactions/Transactors.md) with one
row per deliberate difference, giving the UE behaviour, the Durin behaviour, the
reason, and the guarding test. The table doubles as the list of outstanding
contract debt, so each row can be retired deliberately rather than by accident.
Rows that cannot name a guarding test are the ones whose rationale is unexamined.

## Candidate Directions

None selected, none validated. Ordered by cost-benefit.

| Id | Direction | Removes | Risk |
| --- | --- | --- | --- |
| S1 | One explicit history access state replacing the nine predicates | Drift between near-duplicate conditions | Low; pure refactor, 117 history cases are the safety net |
| S2 | Funnel `History` and `UndoBarriers` mutation through two helpers that always remap | Four independent remap sites | Low |
| S3 | Cache finalized `OwnedBytes` on `FTransaction` | Per-query deep accounting; part of `bTraversingHistory` | Medium; requires proof nothing resizes after finalize |
| S4 | Delete `FTransactionObjectReferenceSet`; move `GetTransactionObjects` behind test access | Dead surface | Very low |
| S5 | Single capture-admission helper shared by both capture entry points | Duplicated six-step validation | Very low |
| S6 | Restore a dev-only `CheckState()` equivalent, as UE has | No cheap invariant containment after operations | Very low |
| S7 | Separate programmer invariants from domain-callback failures in `TransactionFault` | Process termination on observer throw | Medium; semantic change |

F5 and S7 interact: today the code is defensible but undocumented, and the
documentation gap is the actual risk. S1 and S2 are the highest value per unit of
risk.

## Validation Gaps

- No build was run. No test was run. The repository's own acceptance evidence for
  this subsystem is the recorded `Win64-Debug-DurinEditor` runs in the archived
  simplification plan, not anything produced here.
- F2's cost estimate is structural, not measured. A profile of `Finalize()` on a
  large level would be needed before optimizing; the review asserts only that the
  allocations exist on the path.
- F4's linear-resolution cost is asserted from source, not measured. The object
  table size at which it dominates is unknown.
- The `Archive` layer's 38 transaction-purpose specializations were located but
  not reviewed line by line.
- Not covered at all: the Python `ScopedEditorTransaction` binding, material
  editor edit sessions, and the package-reload participant
  (`FTransactionReloadGuard`).

## Reference

- [Editor transactor core](../Editor/Architecture/Transactions/Transactors.md)
- [Transaction record foundation](../Editor/Architecture/Transactions/TransactionRecords.md)
- [Runtime transaction contracts](../Runtime/ObjectSystem/Transactions.md)
- [Editor transaction simplification plan](../Plans/Archive/2026-11/EditorTransactionSimplification.md)
  — archived evidence for the current UE alignment
- [UE58 transaction architecture](../Plans/Archive/2026-10/UE58TransactionArchitecture.md)
  — the recorded UE 5.8 baseline and its provenance

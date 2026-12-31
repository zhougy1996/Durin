# Transaction System Complexity

**Status:** Open

**Last reviewed:** 2026-12-31

## Scope And Verdict

The editor transaction system has two maintenance costs worth investigating. A change to a synchronous callback must preserve which history operations are legal during that callback. A change to capture or replay must preserve both the property diff and the size reported for retained records. The source establishes those obligations. Their relative runtime cost requires measurement.

The comparison uses the installed UE 5.8.0 release, changelist 53629095. UE paths below are relative to its `Engine/Source` directory. The Durin contracts are the [editor transactor](../Editor/Architecture/Transactions/Transactors.md), [transaction records](../Editor/Architecture/Transactions/TransactionRecords.md), and [runtime transactions](../Runtime/ObjectSystem/Transactions.md).

## Verified Findings

F1 has the highest review priority because history access depends on the callback phase. F2 and F3 identify candidates for measurement. F4–F8 qualify the original findings and record which differences matter when aligning with UE.

### F1 — History access during callbacks

UE explicitly permits temporarily opening transactions during `PreTransactionFinalized` (`Runtime/Core/Public/Misc/ITransaction.h:25`). Its `UTransBuffer::End` broadcasts, decrements the current depth, and checks the current `GUndo` before finalizing. It does not compare the recording's identity before and after the broadcast (`Editor/UnrealEd/Private/EditorTransaction.cpp:1312`). Balanced nesting fits that contract. Canceling or replacing the recording is a distinct case.

Durin follows this ordering. Listeners preserve the enclosing recording and balance temporary scopes before returning. The buffer disables checked history queries throughout Undo/Redo, including expiry and queue retirement. Queue removal publishes the new cursor and barriers before releasing records whose destructors may inspect history. These sites have different requirements. [End and replay implementation](../../Engine/Source/Editor/DurinEd/Private/Transactions/Transactor.cpp)

At `0d2cb5aa1`, `FTransactionToken::IsRecording` checks the owner and operation identity. `GetTransactionCallback` separately exposes the matching start or pre-finalization event during its synchronous broadcast. [Property handle interactions](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyHandleInteraction.cpp) use that event to allow edits during an active drag and to reject a callback-bound writer outside its phase. A matching token alone cannot answer whether a writer may publish. Compare a nested edit during the broadcast with an attempted write after it returns, while the enclosing recording is still active.

Replay and reload validation use `CanAccessReplayHistory`, which requires writable history, an inactive buffer, and no global recording. Reinstancing uses `IsHistoryIdle`, which permits another buffer to own the recording. `CanInspectReplayHistory` permits read-only queries during reload and shares the global replay check with history writes. Computing one access state before a reentrant broadcast could leave the caller with stale permissions. A refactor would need to preserve the answers at each callback boundary. The history tests cover callback visibility and balanced nesting. [Access predicates](../../Engine/Source/Editor/DurinEd/Public/Transactions/Transactor.h) · [History tests](../../Engine/Tests/Native/EngineTests/Private/Editor/TransactionHistoryTests.cpp)

### F2 — Tagged-byte comparison and capture costs

Both engines compare serialized bytes grouped by field. UE looks up tagged blocks by name, compares their lengths and calls `FMemory::Memcmp`. Ordinary edits compare old and new captures directly. The resurrection branch can use a cached archetype as a baseline (`Runtime/CoreUObject/Private/Misc/TransactionCommon.cpp:536–653`).

Durin captures the baseline in `CaptureWhole`. For an ordinary whole-object record, `CaptureAfter` performs one additional capture at finalization and compares it with that baseline. A prior explicit snapshot can add a further diff. Full capture uses the object's serialization entry point. The transaction writer collects schema, field ranges, reference offsets and version context. [Capture and finalization](../../Engine/Source/Editor/DurinEd/Private/Transactions/TransactionObjectRecord.cpp) · [Transaction writer](../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionSerialization.cpp)

Durin's `FindField` linearly matches declaring type, name and reflected status. Repeating that search can make field matching quadratic in field count. `Normalize` copies a payload on demand when patching reference indices. The native-data comparison can build buffers for bytes outside reflected fields. Those gaps represent valid native data, so a requirement that reflected ranges cover the entire payload would reject valid captures. The diff also reports object metadata and non-property changes. A useful benchmark would vary field count, reference density and native payload size independently. [Diff implementation](../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionDiff.cpp)

### F3 — The default history budget executes in production

UE sums serialized payload lengths and reported custom-change sizes in `FTransaction::DataSize`. Its editor reads `[Undo] UndoBufferSize`, defaults to 256 MiB when the setting is absent, and calls `UTransBuffer::Initialize` (`Editor/UnrealEd/Private/EditorTransaction.cpp:1084` and `Editor/UnrealEd/Private/EditorServer.cpp:1253`).

Durin initializes its soft budget to **64 MiB**. At the end of history, an outermost `Begin` with a positive budget follows UE's two-pass algorithm. It sums the payload sizes and then remeasures and subtracts entries starting with the oldest. Replacing a redo suffix takes precedence. The default budget needs no setter call. Overflow or a throwing size callback can reject admission, and `GetUndoSize` can return `SIZE_MAX`. [Default budget](../../Engine/Source/Editor/DurinEd/Public/Transactions/Transactor.h) · [Budget preflight](../../Engine/Source/Editor/DurinEd/Private/Transactions/Transactor.cpp) · [Accounting contract](../Editor/Architecture/Transactions/Transactors.md)

Durin now measures the primary serialized payload and reported command size. A size cached once at finalization can become stale when replay captures an inverse or swaps payloads. Size callbacks are read-only by contract. Any cache proposal needs an invalidation rule and a measured benefit for the relevant history size. [Inverse capture](../../Engine/Source/Editor/DurinEd/Private/Transactions/TransactionObjectRecord.cpp)

### F4 — Persistent identity resolution

Durin records a stable root and a chain of name, exact class and template-category flags. A valid cached leaf can be checked by walking its outer chain. Fallback looks up each parent in the object table's `OuterToObjects` index and scans that parent's children. Its work depends on depth and sibling counts. Ambiguous matches return null. Hierarchy hashes also walk the chain. [Reference resolution](../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionObjectReference.cpp) · [Outer index](../../Engine/Source/Runtime/CoreDObject/Private/DObject/DObjectArray.cpp)

For a plain root, `Get()` can return a retained garbage object until destruction starts. For a hierarchy it delegates to `Resolve()`. The header and record contract already document the root lifetime distinction. [Declaration](../../Engine/Source/Runtime/CoreDObject/Public/DObject/TransactionObjectReference.h) · [Record lifetime](../Editor/Architecture/Transactions/TransactionRecords.md)

### F5 — Terminal failures are part of the contract

An exception escaping a synchronous finalization observer reaches a terminal fault boundary. Durin documents the phase, transaction ID and original cause for these faults. Earlier records or observer side effects may already have been applied. Continuing with read-only history would require defining what happens to that partial state. [Fault boundaries](../../Engine/Source/Editor/DurinEd/Private/Transactions/Transactor.cpp) · [Lifecycle and replay fault contract](../Editor/Architecture/Transactions/Transactors.md)

UE's `if (ensure(!GIsTransacting))` guards admission. `DO_ENSURE` controls diagnostics; with diagnostics disabled the expression still provides the branch condition. This guard supplies no evidence about UE recovering from an exception in an equivalent observer (`Editor/UnrealEd/Classes/Editor/TransBuffer.h:74` and `Runtime/Core/Public/Misc/AssertionMacros.h:467`).

### F6 — Package dirty checkpoints

Durin captures the current save count when a package first enters the recording. A later save advances that count, so replay can distinguish an intervening save from the captured dirty bit. Saves before the first capture precede the baseline. The ordering described in the original report provides no stale-dirty-bit reproduction.

A committed outermost End does incur an additional record walk to collect affected packages after finalization and the transient check. `PreparePackageRecords` drops obsolete package entries and adds missing ones. `SavePackage` preserves the original checkpoint for an existing entry. A transient End takes the restoration path instead. [Checkpoint and publication code](../../Engine/Source/Editor/DurinEd/Private/Transactions/Transactor.cpp) · [Save-during-recording coverage](../../Engine/Tests/Native/EngineTests/Private/Editor/TransactionHistoryTests.cpp)

### F7 — UE differences and strength of evidence

| UE observation | What the source establishes |
| --- | --- |
| Budget eviction and undo barriers | UE pushes an absolute cursor in `EditorTransaction.cpp:1584` and removes a prefix in `TransBuffer.h:99–121` without remapping that cursor. The surviving history can therefore have an overly restrictive barrier. Durin remaps it on eviction and restores the previous stack on cancel. The test is `BudgetEvictionRemapsBarrierAndCancelRestoresIt`. |
| Pre-finalize reentrancy and assertion gating | F1 describes the shared callback ordering. F5 distinguishes admission diagnostics from terminal callback faults. |
| Member-owned changed objects | UE clears its member after normal Apply and Finalize. Durin uses operation-local storage. Demonstrating stale observable state in UE would require a path that both interrupts the operation and continues using the transaction. |
| Array records and admission | UE stores array-specific state and validates array arguments before conditionally recording eligible non-PIE objects (`EditorTransaction.cpp:722`). Durin omits separate array records. The layout and entry-point differences alone establish no admission defect. |
| Historic diffs and operation IDs | UE stores historic entries under the object's path at notification time. Its separate `GenerateDiff` path intentionally creates a GUID outside a live operation (`EditorTransaction.cpp:1114–1168`). Durin omits historic diff generation. A broken UE consumer would need separate evidence. |
| Partial cancellation | UE coerces a nonzero start index to zero and cancels the recording (`EditorTransaction.cpp:1419`). Durin adopts whole-recording cancellation. |
| History membership query | UE's `IsObjectInTransactionBuffer` obtains per-transaction object lists. The editor forwards this query and the skeletal-mesh importer calls it (`EditorServer.cpp:1336` and `Factories/EditorFactories.cpp:6580`, both under `Editor/UnrealEd/Private`). Durin omits this public query. |

The [transactor contract](../Editor/Architecture/Transactions/Transactors.md) already specifies cursor movement, eviction, barrier restoration, callback visibility and fault behavior. The narrower documentation opportunity is to connect a deliberate difference to its UE source, rationale and regression test. The barrier example above has all three. [Durin implementation](../../Engine/Source/Editor/DurinEd/Private/Transactions/Transactor.cpp) · [Regression coverage](../../Engine/Tests/Native/EngineTests/Private/Editor/TransactionHistoryTests.cpp)

### F8 — Removed and test-only surfaces

- Durin removed the unused `FTransactionObjectReferenceSet` in commit `83021a8b7`. The owning CoreDObject target built successfully. UE 5.8 has no same-named wrapper in the inspected engine source. Its object record visits the serialized persistent references directly (`Editor/UnrealEd/Private/EditorTransaction.cpp:598`).
- Durin's `GetTransactionObjects()` has test callers in transaction history, object events, viewport interaction and material graph operations. UE exposes the query and uses it in production, including to decide whether an Undo affects the open Blueprint (`Editor/Kismet/Private/BlueprintEditor.cpp:3958`). Restricting Durin's API would be a separate compatibility decision.
- Durin's `SetMemoryBudget()` has test callers. UE supplies the equivalent limit at initialization (F3). Durin's scope binding uses `HistoryId` to verify the owning buffer, and a history test also reads the field. [Durin editor API](../../Engine/Source/Editor/DurinEd/Public/Transactions/Transactor.h) · [Scope binding](../../Engine/Source/Editor/DurinEd/Private/Transactions/Transactor.cpp)

## Validation Gaps

The 2026-12-21 review checked Durin against the earlier static UE comparison. The UE source was not rechecked. Existing test cases identify intended behavior; the review did not rerun them. The CoreDObject build validated the isolated F8 deletion. No runtime measurements rank diffing, accounting or identity lookup. Timing a representative capture and budget preflight would distinguish an optimization opportunity from a maintenance concern. The Python binding, material edit sessions and package reload participant remain outside this comparison.

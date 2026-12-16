# Editor Interaction Architecture Plan

Summary: Keep property, material and viewport edits local to their tools. Simplify property calls and protect independent Undo records.

Last reviewed: 2026-12-14

Status: Archived
Completed: 2026-12-14

## Current Status

Stages 0–3 and 5–8 are complete. Stage 4 was cancelled on 2026-12-14 and its prototype was discarded. Each tool settles its own edits. Independent property views may reject conflicting work before mutation. Graph commands retain natural nesting.

### Stage 8 evidence

- **C1–C3** The workspace scan covered Engine, Sandbox and RoadWeaver sources and tests. No lease, explicit parent or legacy property control entry point remains. Synchronous commands and widget delivery now check resolved targets at the same write boundary. A popup requests a preview snapshot. Independent views, nested listeners, retired recordings, reentrant callbacks and preview restoration remain covered by editor operation and property tests.
- **C4–C5** Material and function Apply and deactivation share `FMaterialEditor::FinishPendingEdits`. Publication and session replacement guards remain local. Compound controls still need the assignment API for detached drafts and release observations. The owning Details guide describes these cases. No global coordinator was added.
- **C6–C7** Map and override tests retain key and row replacement coverage. Graph parameter and root input frames serve different draft types. Text drafts use frame presence to detect disappearing rows. The viewport still owns capture and cancellation replay. No transaction or ImGui state moved into the editor engine.

Replaced `FrameKeepsLastIncomingProposalAfterOutgoingFinalValue` and `FrameReplacesReusedIdAndCommitsReleaseWithoutValue` with `WidgetHandoffKeepsFinalValueAndOnlyLastIncomingEdit`. It checks actual reflected values, discarded input, ID reuse, hold and release without assignment and two independent Undo entries. `CustomWidgetReusedIdAndSynchronousCommandRespectQueuedValues` retains replacement without explicit release. `FailedOrReentrantSettlementBlocksIncomingControl` keeps failure injection at the frame boundary.

On 2026-12-14, tree `73857c1143a659f320dfaa5177b4244d1a5086fb` based on `68044dc92` passed the Win64-Debug-DurinEditor all build on Windows MSVC x64. Shared editor interfaces cross module and project boundaries. Only documentation differs from this tested tree.

The affected analysis identified DurinEd, MaterialEditor and three directly affected test targets. Selection `@domain=property-editor+editor-operation+material-editor-interaction+material-graph-editing+material-editing-persistence+material-compilation+road-scene+world,stack=editor` included those targets and covered transaction history, property controls, graph hosts, persistence and project consumers. AssetDetailCustomizationTests, EditorPropertyTests, LevelMutationTests, WorldTests, MaterialCompileLifecycleTests, MaterialEditorInteractionTests, MaterialGraphEditingTests, MaterialEditingPersistenceTests, EditorOperationTests and RoadEditorIntegrationTests passed 1,182 tests. TextureTests (156), ViewportTests (179) and SplineTests (71) covered other Details and capture consumers. In total 1,588 passed. The optional Vulkan water preview comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset.

### Stage 7 evidence

`CommitPendingEdits` settles queued parameters and root inputs and checks text, literal and port commands before publication. `CancelPendingEdits` discards pending input. Pointer reset no longer cancels other controls. `ParameterHandoffHasTheSameHistoryInBothDrawOrders` covers queued commit and cancel, and `RootInputDragPreviewsAndCommitsOneUndo` also exercises an explicit commit while dragging. The graph nesting and partial recording tests remain in the graph editing suite.

Viewport tests cover busy capture, replay with fallback, restoration after a replacement recording ends and normal destruction. `ShutdownReleasesDeferredCaptureWithoutWritingIntoReplacement` covers terminal shutdown during a foreign recording. This leaves the preview in place and releases capture with a diagnostic.

On 2026-12-14, tree `4b7e57ce1892bad71112ac25d5eba493dce990ee` based on `a0ad3c8cb` passed 553 tests on Win64-Debug-DurinEditor with Windows MSVC x64. Module selection included unrelated cook, MCP and GPU targets. The editor domain set for material compilation, editing persistence, editor interaction and graph editing passed 41, 66, 81 and 115 tests respectively. ViewportTests passed 179 and SplineTests passed 71. The optional Vulkan comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset. Only documentation differs from this tree. Workspace acceptance remains in Stage 8.

### Stage 6 evidence

The view retains the insertion draft and ImGui identity. `FPropertyValueDraft` performs checked Map renames. The handle advances the bound key after publication. `MatchesContinuousEdit` checks the exact key. Whole-root snapshot replacement cannot infer which key changed. `MapEditsPreserveStableKeyPathsAndStructuralKinds` records this contract and `MapKeyInteractionRetainsIdentityAndCommitsHiddenOrEscapedEdits` verifies explicit rename, duplicate correction, rehash, sibling reuse, removal during a hook and replay.

Material widget callers report values to the panel model. The model prepares the detached assignment against the record's value field. `BindArrayRow` captures the stored name information and ID. The handle resolves the current row on the live owner. `QueuedOverrideRejectsRemovedAndReplacedRows` and `ColorPopupCoalescesReflectedOverridesAndEscapeKeepsTheLastValue` cover removal, same-name replacement and restoring a relocated preview without changing siblings. A row recreated with both identity fields unchanged is the same logical row.

On 2026-12-14, tree `488f665c1f4173d046777585bdc97c94bf375d88` based on `5c2a0f99b` passed the Win64-Debug-DurinEditor all build on Windows MSVC x64. The shared target layout changed across modules. Workspace searches covered Engine, Sandbox and RoadWeaver. The same ten editor targets as Stage 5 passed 1,184 tests, including 81 in MaterialEditorInteractionTests. TextureTests passed 156 and ViewportTests passed 178. The optional Vulkan comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset. Only documentation differs from this tree.

### Stage 5 evidence

MonaImGui reads item and compound state. `FPropertyView` is the UI adapter. It keeps the existing local frame for ordering and uses the existing context argument for `EditItem` and `ColorPicker`. A continuous command updates the session synchronously without a reserved widget ID. Empty UI frames leave it open. Map keys and dynamic material rows were left for Stage 6.

`NumberAndTextHandoffHasTheSameUndoBoundariesInBothDrawOrders` runs with built-in and custom numeric controls and checks final notifications and replay. `MixedWidgetHandoffCommitsTwoEntriesInBothDrawOrders` covers the outgoing final proposal. `ColorPickerGroupsMultipleDragsAndCancelsAbandonedPreview` exercises both picker entry points. `QueuedInputCannotWriteIntoReplacementRecording` checks that an early failure reaches the panel.

On 2026-12-14, tree `1cb19e914a051d1de9ac97a1ef52ddfd23e534bd` based on `7ae8b6b7a` passed the Win64-Debug-DurinEditor all build on Windows MSVC x64. Shared UI headers affected several editor modules. The ten editor targets listed in the C1 evidence passed 1,183 tests. TextureTests passed 156 and ViewportTests passed 178. The optional Vulkan water preview comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset. Only documentation differs from this tree.

### C1 simplification before Stage 5

The ownership cleanup from Stage 8 was brought forward. The following contract supersedes the explicit parent requirement in the historical Stage 1 and 2 evidence.

- Synchronous property sessions and commands join the current editor batch. Replace `Begin(Handle, Outer)` with `Begin(Handle)` inside the batch. Passing false disables only the creation of new history. An enclosing operation still captures eligible changes.
- The session holds an optional owning scope and checks recording identity directly. Remove the lease, its ownership enum, the parent overload and lease-only tests. Keep two local guards. A direct setter between property updates could otherwise join a drag. A proposal or `Modify()` hook could replace history before publication.
- `NestedSessionsShareOneUndoWithoutClosingTheOuterScope`, `SessionCannotAdoptARecordingStartedAfterBegin` and `TransactionStartedEditExpiresWhenTheCallbackReturns` cover grouping, repeated closure, stale parents, idle sessions and expiring grants through production APIs. Existing preview, destruction and protected cancellation tests cover cleanup. `SynchronousCommandJoinsBatchButQueuedWidgetCannot` keeps delayed UI delivery separate from synchronous work.

UE 5.8 uses nesting depth in `TransBuffer.h` and cancels all depths in `EditorTransaction.cpp`. Durin follows those rules for transaction scopes. A property session participating in an outer batch holds no additional depth. Durin checks transactor and operation identity in addition to the scope index used by UE's `ScopedTransaction.cpp`. UE's `SPropertyEditorNumeric.h` opens history on slider movement. Durin delays its own scope until input and leaves finalization with the session.

On 2026-12-14, tree `02d548d42476ea0964c87eabd0f4f7b02ea3bd18` based on `b79ac3d41` passed the Win64-Debug-DurinEditor all build on Windows MSVC x64. Removing a public transaction header and changing the embedded session affected multiple modules. Workspace searches covered Engine, Sandbox and RoadWeaver. Module-based affected selection included unrelated asset and codec suites and missed material interaction. The editor domains and direct texture and viewport runs cover the migrated callers.

1,517 tests passed across AssetDetailCustomizationTests (3), EditorPropertyTests (118), LevelMutationTests (83), WorldTests (258), MaterialCompileLifecycleTests (41), MaterialEditorInteractionTests (80), MaterialEditingPersistenceTests (66), MaterialGraphEditingTests (116), EditorOperationTests (408), RoadEditorIntegrationTests (10), TextureTests (156) and ViewportTests (178). One optional Vulkan water preview comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset. Only documentation differs from the tested tree.

### Stage 3 evidence

C3 is implemented in [Edit Session Lifecycle](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle). The two Begin overloads now take a generic preview request. Property views and material parameter widgets still decide popup acceptance and cancellation. The session retains only an optional leaf snapshot and publishes restoration through the handle's existing draft path. A readback verifies the result before discarding owned history. Ordinary drags retain published values.

- `CancellingElementPreviewRestoresOnlyTheEditedValue` previews an integer array element twice, grows the array and changes a sibling. Cancellation restores only the targeted element and publishes one final ValueSet.
- `ColorPickerGroupsMultipleDragsAndCancelsAbandonedPreview` covers real popup input. `CancellingChangedNestedPreviewPreservesOuterUndo` and `PickerCancellationRestoresColorAndPreservesOuterUndo` protect explicit batches. `FailedPreviewRestoreKeepsReflectedMemberUndoable` and `RestoreFailureClosesTheGestureWithItsDiagnostic` cover rejected and unreadable values.

On 2026-12-14, tree `4330bdfd195857c646e8206518bd071b1f555e93` based on `b93b07fb5` passed the Win64-Debug-DurinEditor all build on Windows MSVC x64. Property views and material graph canvases embed the changed session type. Workspace searches covered Engine, Sandbox and RoadWeaver. Module-based affected selection missed the material consumers, so direct property tests were supplemented by editor-operation, material-editor-interaction, material-graph-editing and road-scene domains.

732 tests passed across EditorPropertyTests (114), EditorOperationTests (412), MaterialEditorInteractionTests (80), MaterialGraphEditingTests (116) and RoadEditorIntegrationTests (10). One optional Vulkan water preview comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset. Only documentation differs from the tested tree.

### Stage 2 evidence

- C1. At Stage 2 the session kept one in-place `std::optional<FScopedTransaction>` inside its lease. The owning scope and borrowers shared a non-owning `FTransactionToken`. The C1 simplification above supersedes this intermediate design.
- C2. Property views and material graph parameter editors own `FPropertyEditSession`. The session retains the target, applies input through the handle and defers reentrant finish. Frame observations stay in the view. Direct tests use the production API, replacing the test input wrapper. One-shot commands still use the handle.
- `PendingSessionCapturesOnlyOnFirstInput` checks activation, including cancellation before the first picker update. `ReplacingTheRecordingDuringModifyBlocksSessionPublication` complements the proposal replacement case. In-place closure and destruction replace move coverage. Explicit batches, stale borrowers, shutdown, callback expiry, reentrant finish and widget notifications remain covered. Stage 3 will remove picker-specific state.

On 2026-12-14, tree `5d774af08f77589621259fc828c6a92fc325d416` based on `a0f546bcf` passed the Win64-Debug-DurinEditor all build on Windows MSVC x64. Shared scope and session layouts affect multiple modules. Workspace searches covered Engine, Sandbox and RoadWeaver. Removing the shared test helper broadened affected selection to unrelated suites. Editor domains and direct texture and viewport runs covered the migrated callers.

1,516 tests passed across AssetDetailCustomizationTests (3), EditorPropertyTests (113), LevelMutationTests (83), WorldTests (258), MaterialCompileLifecycleTests (41), MaterialEditorInteractionTests (80), MaterialGraphEditingTests (116), EditorOperationTests (412), MaterialEditingPersistenceTests (66), RoadEditorIntegrationTests (10), TextureTests (156) and ViewportTests (178). One optional Vulkan water preview comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset. Only documentation differs from the tested tree.

### Stage 1 evidence

Stage 1 introduced an explicit parent argument for property gestures. The [recording contract](../../../Editor/Architecture/Transactions/Transactors.md#property-sessions-and-nesting) and [property contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#history-submission) now describe the simplified synchronous nesting rules.

- `IndependentViewsCannotBorrowAnotherDrag` and `CommandCannotJoinAnotherViewsDrag` replace the first two defect expectations below. The losing request makes no change. A retry after release preserves separate Undo entries. Retry after release is an accepted outcome.
- Lease tests cover move and destruction, repeated close, attempted borrower discard, expired parents, unrecorded edits, foreign recordings and callback grants expiring between start and finalization. A proposal replacing its recording cannot publish into the replacement. Existing shutdown, protected cancellation and nested listener checks remain.
- The failed preview restoration test now rejects the restore proposal directly because an independent setter cannot enter a leased gesture. `GenericHookRejectsNestedEditOfSameTarget` retains same-target reentrancy coverage.

On 2026-12-14, tree `671bf44bafdabaccd4620ac91bae7ee5ee49b8ae` based on `fff5e3fb4` passed the Win64-Debug-DurinEditor all build on Windows MSVC x64. The embedded control layout changed across modules. Workspace searches covered Engine, Sandbox and RoadWeaver. Module-based affected selection included unrelated asset and codec tests and missed material interaction. The editor domain set for property-editor, editor-operation, material-editor-interaction, material-graph-editing and road-scene plus direct ViewportTests covered the relevant consumers.

910 tests passed across EditorOperationTests (412), EditorPropertyTests (111), AssetDetailCustomizationTests (3), MaterialGraphEditingTests (116), MaterialEditorInteractionTests (80), RoadEditorIntegrationTests (10) and ViewportTests (178). One optional Vulkan water preview comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset. Only documentation differs from the tested tree.

### Stage 0 source baseline

The following observations describe the pre-migration implementation at `60fa4d01a`.

| Observed boundary | Evidence and consequence |
| --- | --- |
| Property view | `FPropertyView` holds both `Controls` and `Gesture`. Explicit continuous submissions reserve widget ID zero. The same boolean return type describes acceptance, success or change depending on the call. |
| Recording | `FPropertyControl::BeginGesture` can borrow the current recording. `DTransactor::Cancel` discards the whole recording even from a nested scope. Direct handle setters use `PreparePropertyWrite` and a scoped transaction. Suppressing a new scope still permits capture through `Modify()`. |
| Material | `MaterialGraphCanvas` owns parameter and root input frames. Graph commands use scoped transactions. Working-copy Apply and Discard have their own lifetime. |
| Viewport | `FTransformGizmoTransactionProvider` rejects an existing recording, emits `FChange` and can replay before cancellation. A property snapshot alone cannot implement that behavior. |

### Stage 0 observations and acceptance changes

The following tests exercise real views, command paths and tool providers with simulated input. The first three rows characterize defects. Update their names and expectations as soon as the corresponding path gains ownership checks. A rejection must occur before mutation and leave the original owner intact.

| Test | Reproduced behavior | Required outcome |
| --- | --- | --- |
| `IndependentViewsCurrentlyShareHistoryWhenIncomingSettlesFirst` | Both values start at 5. A writes 7 then releases at 8. B writes 9 then releases at 10. A first gives two Interactive events and one ValueSet per object, then two Undo steps. B first borrows A's recording. A closes it while B still reports editing. B's final write fails with a stale recording diagnostic, leaving 9, one Interactive and no ValueSet. One Undo resets both. | Reject B while A is active without changing either value. After A finishes, B can retry. Undo B first, then A. |
| `CommandDuringDragCurrentlyFlushesOnlyItsOwnView` | A drag to 8 and a command setting B to 9 publish one final ValueSet each. The same view closes A before B and records two entries. Another view leaves A active, then one Undo resets both. | Settle local input before a dependent command. A different view can refuse the command while A is active. |
| `GraphCommandCurrentlyJoinsUnrelatedPropertyDrag` | Creating a scalar constant emits one graph notification and retains the light intensity drag's recording ID. Finishing the drag leaves one entry. Undo removes the node and restores intensity. | Retire this synthetic conflict baseline. Preserve nesting in `GraphChangesJoinAnOuterRecording`. |
| `IdleGizmoYieldsToPropertyRecordingWithoutReportingFailure` | A simulated foreign recording blocks capture and movement and remains open. Ending it adds no history. A fresh press moves the target and one Undo restores it. | Preserve refusal while busy and retry after release. Keep `ForeignRecordingDefersRestoreWithoutJoiningItsHistory` for the reverse conflict. |
| `CancellingChangedNestedPreviewPreservesOuterUndo`, `PickerCancellationRestoresColorAndPreservesOuterUndo` | Restoring 8 to 5 leaves the explicit outer edit active. Its one Undo restores 0. Color restoration also preserves the sibling intensity edit. | C1–C3 must preserve authorized outer writes and local restoration. |
| `QueuedInputCannotWriteIntoReplacementRecording`, `HostShutdownKeepsDragValueAndCannotEndReplacementRecording` | A queued 9 after cancellation cannot overwrite 8 or close the replacement. The ID can be reused for 10 and Undo returns to 8. Replacing the whole editor also invalidates the old session. | Keep late write and late finish rejection across both identity changes. |

### Integration decisions

- **C1–C2** Bind a session to its editor and current operation at Begin. Never adopt a later recording. A busy independent widget may refuse before mutation. Direct synchronous work can join the current editor batch.
- **C1** Validate the operation on entry and exit. Listeners admitted at transaction start or pre-finalization must finish before the broadcast returns. Retain protected cancellation checks.
- **C3–C4** Each host finishes its own edit on deactivation or teardown. Preserve ordinary published values and request restoration for abandoned previews. A dependent command may stop if editing is still active.
- **C5** Resolve widget ordering inside each view. A skipped table still signals completion. Headless edits need no draw callback.
- **C6–C7** Preserve stable logical targets and tool-specific capture. Graph parameter and root input frames settle separately in `MaterialGraphInputDetails.cpp`. Preserve scoped transaction nesting in `MaterialGraphCommands.cpp`.

### Test cleanup and validation

- Combined `ObjectReplacementCommitsDrag` and `ReadOnlyTransitionCommitsDrag` into `OwnerAndReadOnlyTransitionsKeepPublishedDragWithoutHistory`. Both branches check ownership, published value, final notification and absence of history.
- Combined `CanceledPropertyScopeRetiresBeforeNextRecording` and `RetiredRecordingDiscardsLatePreviewInput` into `RetiredRecordingRejectsLateInputAndFinish`. Retained late input, cancellation, diagnostic, replacement survival and notification count. Removed unused ImGui setup from `SwitchCommitsOutgoingControlBeforeIncomingCancellation` and reused the typed assignment helper.
- Keep same-view mixed controls, number/text and picker handoffs for real widget boundaries, Map key identity for container safety, view destruction for terminal publication and frame-level ordering, ID reuse and reentrancy until Stage 5 provides replacements. These cover distinct failure modes.
- On 2026-12-14, Win64-Debug-DurinEditor, Windows MSVC x64, the affected selection covered all four changed test files. All 404 tests passed on final inputs represented by tree `44282ed975f106d72c666886dc5790dc57e6cbcf`. MaterialGraphEditingTests (116) and ViewportTests (178) passed through CTest. EditorPropertyTests (110) passed again directly after extending the incoming gesture through release. Only that target changed after the affected run. Subsequent plan edits have no native inputs.

## Goal

A widget author draws the control and reports its result once. A command author can change a property without a view or ImGui context. Independent edits may wait for an active gesture to finish. Successful independent changes produce separate Undo entries. Only an intentional batch combines them.

Keep object capture through `Modify()`, existing transaction records, replay, detached validation, package dirty rules and editor notifications. Start within existing modules. Avoid a new history backend, a generic command bus or a parallel long-lived compatibility API.

## Design decisions for Stages 2–8

| Responsibility | Decision and UE reference |
| --- | --- |
| Recording | Follow `FScopedTransaction` in UnrealEd. Prefer one in-place owning scope per edit. Keep Durin's stronger history and operation checks. A borrower may validate identity but has no end or discard operation. |
| Property editing | Evolve `FPropertyControl` into `FPropertyEditSession` in place. The property host owns it. Reuse `IPropertyHandle` for direct writes and publication. Keep transaction closure with the owner even where UE's `SPropertyEditorNumeric` and `FPropertyValueImpl` split that work. |
| Delayed start | Borrow the pending-to-active behavior of `FTrackingTransaction` in `LevelEditorViewport.cpp`. An observed item can wait for a valid proposal without opening history. Represent pending input in the existing adapter. Add no tracking class or second state machine. |
| Input and capture | Follow the local capture and termination model of `UInputRouter`. Keep ImGui observations in the UI layer. Each tool owns its gestures and restoration. |
| Tool changes | Follow the division between `IGizmoStateTarget` and `IToolContextTransactionProvider`. Reuse Durin's transform state target and provider. Graph edits keep their own working copies and command grouping. |

Keep these responsibilities in existing modules. Start with concrete methods and scoped values. Extract shared types where real callers duplicate behavior or the type prevents an invalid state. Avoid a universal session, edit-value variant, provider hierarchy or global event bus.

## Target call sites

These are illustrative acceptance examples. Keep one public path for each intent. Prefer existing typed handles where available.

```cpp
// The host supplies UI and handles settlement once for the whole panel.
float Value = 0.f;
if (Speed->GetValue(Value) != PropertyEditor::FPropertyAccess::Success) return;
const bool Changed = ImGui::DragFloat("Speed", &Value, 0.1f);
UI.EditItem(Context, Speed, Changed, Value);
UI.ColorPicker(Context, "Tint", Tint);
```

```cpp
// Synchronous one-shot command, including headless callers.
return Speed->SetValue(10.f);
```

An explicit multi-update property command uses a local `FPropertyEditSession` with the same handle. It checks `Begin(Handle)` and each `Update(Value)`, then calls `Commit()` or `Cancel()`. Cancel requests restoration only for previews. The command needs no synthetic ID or frame callback. Low-level setters never terminate another tool. The host checks a single settlement result for errors and refresh. Widget code never supplies a transaction, untyped storage callback, row rebinding callback or per-item finish call.

## Contract decisions

The linked documents own the current rules. Stage evidence records migration decisions and verification.

| Contract and owner | Accepted rule | Stage |
| --- | --- | --- |
| C1 [Recording ownership](../../../Editor/Architecture/Transactions/Transactors.md#transactions-and-scoped-recording) | Use `FScopedTransaction` for owned history. Reuse its identity checks for implicit participation in an enclosing batch. Separate history discard from value restoration and preserve nested listener limits. | 1, 2, 8 |
| C2 [Edit lifetime](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle) | The property host owns a concrete session with a live handle and optional preview baseline. Each other tool owns its own edit state. Distinguish queued input from applied changes, unchanged values, deferred completion and failures. Preserve successful early writes in the host result even if later work fails. | 2 |
| C3 [Preview and publication](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#history-submission) | Ordinary drags retain published values. Preview restoration uses a target-specific baseline. Keep one final ValueSet for a successful changed drag. Undo recording and preview restoration have separate outcomes. | 3 |
| C4 [Host transitions](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#host-transitions-and-teardown) and [actions](../../../Editor/Architecture/PropertyEditing/EditorFunctionActions.md) | Each host finishes only its own edits. Save, history and actions may refuse while busy. Failed or deferred local completion blocks dependent work. | 5, 7 |
| C5 [Widget submission](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#view-ownership-and-submission) | Only the UI adapter observes ImGui IDs, item state, popups, Escape and missing rows. It owns proposals until delivery. Explicit commands remain synchronous. | 5 |
| C6 [Targets and containers](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-targets) | Bind logical row identity to the target. Re-resolve before mutation and restoration. Keep Map rename collision checks and snapshot-based lookup in the container implementation. | 6 |
| C7 [Material operations](../../../Editor/Architecture/Materials/MaterialGraphOperations.md#transactions-and-gestures) and [viewport editing](../../../Editor/Architecture/LevelEditing/ViewportEditing.md) | Keep scoped graph nesting and local gizmo capture refusal. Keep domain-specific update, cancel and replay paths. Preserve graph working copies, domain validation, viewport change records, cancellation replay and tool-specific input capture. | 7 |

## Implementation Stages

Stages run in order except for the early C1 cleanup recorded above. Skip cancelled stages when resolving dependencies. Keep each migration buildable, move all consumers of changed public interfaces across Engine, Sandbox and RoadWeaver, and remove temporary shims as soon as the last caller moves.

### Stage 0: Characterize ownership and simplify test coverage

- [x] Identify the first property, material and viewport recording boundaries and the contracts above.
- [x] Trace entry points including direct handle writes, scoped commands, inactive panels, graph edits and gizmo capture. Locate the editor lifetime and common UI frame boundary. Decide how admitted synchronous callbacks inherit ownership and how legacy unowned recordings are detected.
- [x] Exercise two views in both orders, a command during a drag, explicit outer edits, a busy gizmo and external cancellation followed by replacement. Record object values, notifications, history entries and which recording survives. Separate observed defects from hypotheses.
- [x] Inventory tests by behavior. Map every unique regression to a retained or replacement test using the cleanup rules below. Resolve any intentional behavior change in C1–C7 before implementation.

Exit when each cross-host scenario has an expected outcome, a reproducible baseline and a named test or documented gap assigned to a stage.

### Stage 1: Make recording ownership explicit

- [x] Introduce the lease at the editor transaction boundary. Support starting an owned recording, explicitly borrowing a live one and editing without starting history. Keep ambient recording checks inside the transaction boundary.
- [x] Check transactor identity and recording ID on write and close. Reject unrelated busy recordings before mutation. Preserve eligible capture by an authorized outer transaction even when the caller requests no new history.
- [x] Migrate the property recording path first. Cover stale tokens, owner destruction, nested listeners, shutdown, no-history operation and exactly-once close.

Exit when a borrower cannot end or discard its parent and stale work cannot mutate or close a replacement.

### Stage 2: Simplify property edit ownership

- [x] Move the active handle, edit lifetime and deferred finish from the control and view into one host-owned `FPropertyEditSession`. Replace the old control as callers migrate. Keep widget observations outside the session. Use existing access results for synchronous writes and distinguish queued, changed, failed and deferred outcomes only where callers need them.
- [x] Route one-shot writes through the existing handle. Drive multi-update property edits directly without ImGui. Reuse the same draft, validation and notification path for both. Start recording on the first valid proposal. A rejected or identical edit leaves no Undo entry.
- [x] Try an in-place `std::optional<FScopedTransaction>` for owned history. Share the existing weak transactor and operation checks. Extract a non-owning `FTransactionToken` only if both scope and borrower can use it in place of duplicated identity fields. Give it no start, end or discard methods. A token alone never authorizes a write.
- [x] Test explicit batches, stale parents, replacement during proposal or Modify, shutdown, reentrant finish and expiry between transaction callbacks. Keep the lease internally wherever a replacement would lose protection. Record the remaining dependency and its removal gate. Never give two objects close authority over one recording.

Exit when a local property session works without a view, activation alone creates no history, a drag publishes one final ValueSet and no recording leaks. Verify the direct call above and the same behavior through existing widgets. Stage 5 owns the simplified UI calls.

### Stage 3: Keep preview restoration local to property editing

- [x] Replace the picker flag with an optional property baseline. Capture only the affected value before the first preview write and restore through the handle against the current target. Avoid a policy class or per-tool restore interface. Ordinary drags allocate no preview snapshot.
- [x] Preserve acceptance on normal dismissal and Escape. Escape drops pending input. Explicit cancellation, disappearance, owner change, read-only transition and write failure request preview restoration. Keep published ordinary values.
- [x] Verify several drags in one popup, restoration within an outer edit and failed restoration. On failure report it and preserve undoable changes where history is available. Never discard an outer recording.

Exit when the session contains no picker-specific branch and a non-color property uses the same restoration path. Graph and viewport restoration stay with their owners.

### Stage 4: Coordinate handoff without owning tool state

Cancelled. The prototype was rolled back to `cb6fe4238`. No implementation is required.

- [x] Withdraw automatic cross-tool handoff and its acceptance gates. Keep Stage 1 conflict rejection. Remove the requirements for a global owner registry, window-wide input queue and tracking closed widget IDs across panels.

### Stage 5: Reduce ImGui integration to input adaptation

- [x] Reduce `TPropertyControlFrame` in place to the ImGui adapter. Translate last-item state into begin, update, end and cancel calls. Handle release without a value, ID reuse, popup boundaries, missing widgets and Escape. Keep pending proposals local to the view.
- [x] Provide the simple item and picker calls above. Make panel settlement automatic on normal and skipped draw paths. Check local completion before dependent actions.
- [x] Migrate ordinary and custom Details controls. Remove reserved ID zero, duplicated active state and per-widget transaction plumbing. Preserve errors and changes from early settlement.

Exit when property sessions and transaction interfaces compile without ImGui types. Verify mixed controls in both row orders within one view, including the final release value, one final notification per changed drag and separate Undo entries. A custom scalar widget only draws and reports.

### Stage 6: Separate property presentation and target resolution

- [x] Keep row composition and the property session in the host. Extract drawing functions where they remove duplicated work or isolate container state. Keep insertion drafts local to their UI. Avoid a class or registry for each widget kind.
- [x] Move Map renaming and material row rebinding behind stable target operations. Reject removed or replaced rows. Advance the retained key only after successful publication.
- [x] Verify duplicate correction, rehash, sibling key reuse, deletion before settlement, Undo/Redo and restoring a relocated custom row.

Exit when the view has no separate recording or active Map key, the property session is the only source of active edit state and custom callers pass no storage or refresh callback.

### Stage 7: Migrate material and viewport tools

- [x] Keep natural graph command nesting and local drafts. Separate pointer reset from edit cancellation. Settle pending input before Apply and Compile, and cancel pending input on deactivation.
- [x] Keep the existing transform state target and provider. Verify busy-tool rejection, cancellation replay and teardown. Remove redundant cleanup where possible.
- [x] Exercise graph commit, cancellation, command failure and Undo. Keep viewport replacement, cancellation and shutdown coverage.

Exit when local graph actions check settlement and viewport cancellation handles replay and capture release without cross-tool coordination.

### Stage 8: Remove transitional APIs and verify contracts

- [x] Remove `FTransactionLease` and the explicit parent argument. Verify automatic batch participation and retain only the property guards identified in the C1 simplification.
- [x] Recheck independent setters, callback lifetime, stale publication, protected operations and host replacement after the remaining tool migrations.
- [x] Search all workspace source and test roots for legacy entry points, direct UI recording ownership, redundant frame trackers and abandoned test helpers. Remove remaining shims. Document justified low-level exceptions.
- [x] Review representative scalar, preview, command, material and gizmo callers against the target call sites. Close C1–C7 and any added entries with implementation evidence and owning documentation.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows throughout. At final acceptance cover the workspace all build because shared editor transaction interfaces cross module and project boundaries. Cover transaction, property, material, viewport and affected project consumers. Apply [result reuse](../../../Agents/Testing.md#choose-execution) to unchanged inputs.
- [x] Record revision, configuration, selected tests, retained behavior coverage, results, skips and applicability to final inputs. Validate documentation and plan lifecycle.

Exit when the acceptance examples work, no required behavioral gap remains and every migrated contract has one authoritative home.

## Test cleanup rules

- Keep regression evidence for data loss, Undo grouping and replay, outer recording ownership, stale targets, reentrancy, protected operations and host destruction. Preserve real ImGui coverage for draw order, popup lifetime and disappearance.
- Parameterize repeated order and end-reason cases when setup and expected behavior match. Move lifecycle combinations to headless tests. Keep a small number of end-to-end paths through real hosts.
- Retire tests tied solely to removed helpers or private state after mapping their unique assertions. For example, replace the `FrameKeepsLastIncomingProposalAfterOutgoingFinalValue` and `FrameReplacesReusedIdAndCommitsReleaseWithoutValue` tests only when adapter coverage proves those behaviors. Preserve the failure and reentrancy guarantee independently.
- Record each removal or consolidation with the reason and surviving coverage in the implementing stage. Delete obsolete fixtures and registrations with their last use. Test count is not an acceptance criterion.

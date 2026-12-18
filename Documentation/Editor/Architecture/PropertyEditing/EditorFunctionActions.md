# Reflected Editor Function Actions

Summary: Define CallInEditor layout, invocation ordering, and transaction obligations.

Modules: DurinEd, CoreDObject, Engine

Last reviewed: 2026-12-09

## Shared Details Layout

Append effective inherited `CallInEditor` functions after default properties.
Only void, no-argument functions qualify. Categories group buttons into a
searchable row. Explicit `AddFunction()` placement suppresses default duplicates
by name. Category hiding applies to actions, and `ReplaceDefaultProperties()`
only affects default properties.

A click records an `FEditorFunctionRequest` with the exact object key, function
name, and qualified declaring class. Native overrides inherit the same button
and presentation. A second descriptor with that name fails class linking. Execute it after all rows and table closure. Successful
invocation invalidates the cached layout and reports `bActionInvoked`, including
when property values stay the same. `bChanged` reports property edits.

## Admission And Lifetime

`ExecuteEditorFunction()` checks the game thread, reentrancy, liveness, effective
slot and signature, read-only state, template status, and active editor
transactor. Disabled buttons surface the admission reason. Complete the active
property edit before starting the action's transaction. Failed completion
blocks the call. Hold the resolved object and transactor through synchronous
execution. Nested actions join the enclosing recording.

## Transactions And Author Obligations

Open or join a recorded scope, capture through virtual `Modify()`, and recheck
admission after synchronous capture and dirty callbacks. Dispatch through
`DObject::ProcessEvent()` and publish one full-object `PostEditChange()` before
the scope ends. Undo/Redo restores snapshots through ordinary notifications.
Derived state needs to reconstruct during replay.

Keep effects inside the captured object graph. Actor capture includes its native
root component. Use a domain command for structural changes, uncaptured objects,
or external side effects. Keep invocation synchronous and avoid reentering the
editor message loop.

Final snapshot or history failures can follow applied native writes. Transaction
cancellation discards recording, with already applied writes remaining in the
model. See [Transactors](../Transactions/Transactors.md) for recording rules.

## Related Code

- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/EditorFunctionAction.cpp`
- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailPanel.cpp`
- `Engine/Tests/Native/EngineTests/Private/Editor/EditorFunctionActionTests.cpp`
- [Reflected function flags and dispatch](../../../Runtime/ObjectSystem/FunctionReflection.md)
- [Shared Details layout](PropertyDetailsViews.md#object-view-customization)

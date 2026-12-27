# Slow Task Feedback

Summary: Define shared slow-task progress, lexical work scopes, cancellation, and presentation snapshots without owning execution or an event loop.

Modules: Core, Mona, DurinEd, MainFrame, AssetTools, LevelEditor, AssetForgeBuiltins

Last reviewed: 2026-12-27

## Ownership and Lifetimes

`Misc/SlowTask.h`, `Misc/ScopedSlowTask.h`, and `Misc/FeedbackContext.h` expose
`FSlowTask`, `FScopedSlowTask`, and `FFeedbackContext`. Core contains no ImGui,
Engine, editor, native-window, or work-scheduler dependency for this service.

`FScopedFeedbackContext` lexically redirects `FFeedbackContext::Get()` on the
current thread and restores nested callers on exit. It does not propagate to
workers. Adapters capture the previous feedback before installing a scope; a
fallback must not resolve back to the adapter itself.

`FSlowTask` is a noncopyable feedback lifetime that can be held across ordinary
host frames. Its owner explicitly calls `Complete`, `Fail`, or `Cancel` when the
corresponding operation ends. Destruction removes feedback without publishing a
business result. Terminal transitions are idempotent; later updates cannot
overwrite the first result or diagnostic. Elapsed time freezes at termination;
subsequent snapshots and eligibility checks do not consult the clock again.

`FScopedSlowTask` adds lexical work accounting. It registers on the context's
scope stack for its construction thread. Normal scope exit completes accounting;
exception unwinding fails the scope, and a pending cancellation request cancels
it. These accounting results do not emit success or failure notifications. A
scope must be destroyed on its construction thread. Nested scopes should fit
inside their parent's lifetime; parent completion or destruction invalidates
unfinished descendants.

`FFeedbackContext` serializes updates, cancellation, and snapshot reads, with
independent lexical stacks for each producer thread. Its default instance is
thread-local. Worker producers that need main-thread presentation must use an
explicit shared context observed by the host. Retiring or destroying a context
invalidates surviving task handles: updates become inert, snapshots disappear,
and `ShouldCancel` becomes true. No producer callbacks are retained by the UI.

## Progress and Cancellation

Positive total work enables measured progress. `EnterProgressFrame` closes the
previous frame and reserves a bounded amount of the remaining total for the new
frame. A nested scope contributes its fractional completion to that reservation.
Sequential child operations should reserve separate parent frames. An active
child's message supplies the parent's current phase text; after child retirement
the parent message resumes.

Zero, negative, or nonfinite total work is indeterminate. `SetProgress` adapts an
external fraction, clamped to `[0, 1]`; `nullopt` or a nonfinite fraction means
unknown. An indeterminate child makes its reserved parent frame indeterminate.
Phase indices and product counts are not converted into estimated percentages.

`MakeDialog` requests immediate presentation. `MakeDialogDelayed` measures its
threshold from task creation, so tasks that finish before the threshold never
display a dialog. `GetVisibleTask` selects the newest eligible request and
returns a detached `FSlowTaskSnapshot`. Finished tasks are never eligible. A
snapshot includes title, current message, optional fraction, elapsed time,
details, status, and cancellation availability.

`RequestCancel` accepts an eligible cancellable task ID once. The request is
shared with its lexical descendants, but does not terminate work automatically.
Owners poll `ShouldCancel` at safe boundaries and then stop or roll back their
own operation. Independent root tasks do not share cancellation. `Cancel`
records the terminal result once cancellation has been handled.

## Editor Presentation and Execution

MainFrame samples the owner-thread feedback context on the normal editor
tick, including when the immediate Tools window is hidden. DurinEd's
[FSlowTaskDialogPresenter](../../../Engine/Source/Editor/DurinEd/Private/Feedback/SlowTaskDialog.cpp)
opens a [Mona slow task window](../Application/MonaWidgets.md#slow-task-windows)
only for an eligible task. Its scrollable body shows the title, status and
details. The progress track shows a measured fraction or an animated segment
for unknown work. The footer shows elapsed time and an optional Cancel button.

Cancel, Escape and native close request cooperative cancellation. A request
disables the control and leaves the window open until the task ends. A task
that disallows cancellation ignores close. The presenter checks context and
task identity before forwarding a request. A missing or terminal snapshot
releases modality. A different task starts with fresh controls.

Blocking editor work can scope a presenter around a loop and call
`TickBlocking(Context)` between bounded steps on the game thread. The delete
model scan uses this path. It polls platform events and presents the active
modal at most 30 times a second for the same task. The caller checks
`ShouldCancel()` after a refresh. Scope exit releases input before the next
confirmation, including on early returns. A single long step cannot update
the display until it returns control.

Editor service and workspace initialization are synchronous. Default-Level and
interactive Level activation use the map file utility, which owns the
synchronous load and reports its result. The Level Toolkit reads the current
world after the load. MainFrame continues to present general feedback-context
tasks during ordinary editor frames.

Existing business progress can also project directly to `FSlowTaskSnapshot`
without creating a task or feedback context. `DrawSlowTaskProgress` accepts these
snapshots and can hide elapsed time when the business model has no timing data.
The returned cancel click belongs to the business owner; no task ID or feedback
admission is needed for this embedded presentation.

FBX and glTF import dialogs use the pure `MakeAssetImportFeedback` function to
project phase-local counts, activity, and cancellation from the session. They
embed `MProgressTrack` and direct cancellation to the preview session or,
after submission, to the accepted execution. Continue in background releases
the window while AssetTools retains the execution.
There is no additional task lifecycle, modal, or cancellation latch in the form.

These interfaces follow the nesting and work-frame concepts of Unreal's
[FScopedSlowTask](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Core/FScopedSlowTask),
the dialog and cancellation APIs of
[FSlowTask](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Core/FSlowTask),
and the feedback boundary of
[FFeedbackContext](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Core/FFeedbackContext).
They are not an API-compatible implementation. Durin's context owns progress
feedback; Unreal's output-device and warning-history responsibilities are outside
this service. In particular, this engine supports persistent cross-frame task
owners and detached snapshots. No `MakeDialog` or progress update pumps UI,
tasks or a nested engine tick. Only the editor owner can explicitly refresh
the modal at a safe boundary. Workers publish through a shared context. Execution remains governed by the
[runtime lifecycle](../Application/RuntimeLifecycle.md).

## Example

```cpp
FScopedSlowTask Import(100, "Importing asset...");
Import.MakeDialogDelayed(0.25, true);
Import.EnterProgressFrame(40, "Reading source");
ReadSource();
if (Import.ShouldCancel()) return;
Import.EnterProgressFrame(60, "Building products");
BuildProducts();
```

The example demonstrates work accounting. Its default dialog is visible only
when the owner supplies ordinary UI frames during the operation; a blocking
main-thread call is not made responsive by the feedback API.

## Diagnostic Messages

`FFeedbackContext` also accepts a message sink and exposes `Serialize`, `Error`
and `Warning`. A supplied sink receives severity and a borrowed message view
synchronously on the reporting thread; it owns synchronization and copies any
text needed after the call. The default sink uses Core logging. Reporting does
not change slow-task status or progress, retain messages, or pump work. Editor
commands may accept a context for diagnostics without creating a progress task.

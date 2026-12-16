# Editor Interaction Simplification Plan

Summary: Unify continuous reflected widgets, custom property edits and Map key renames under one frame coordinator in DurinEd PropertyEditor.

Last reviewed: 2026-12-14

Status: Archived
Completed: 2026-12-14

## Current Status

All five stages are complete. Ordinary widgets, custom edits and Map key renames share one frame per property view. Both mixed widget defects from Stage 0 are fixed.

### Stage 4 evidence

Source and test searches in Engine, Sandbox and RoadWeaver confirmed that the secondary tracker and reconciliation helper are gone. Material graph parameter and root input controls still use the shared frame template. The owning documents now cover submission timing, change reporting, preview restoration, recording ownership and host teardown.

View tests verify silent activation and release, one final ValueSet per drag, Escape, missing controls, host destruction, multiple drags per picker and restoration inside an outer transaction. A new replacement-recording regression queues input before external cancellation, checks that the replacement stays open and untouched, then reuses the widget ID and undoes the new gesture. Terminal checks verify that owned recordings close. The tests share scoped ImGui setup and integer assignment helpers.

On 2026-12-14, direct DevTool tests on Windows MSVC x64, Win64-Debug-DurinEditor, passed 942 cases across nine targets. Inputs were `c344c3ed0` plus the final ReflectedPropertyViewTests.cpp blob `ba8760c6c900e8e5d5f43999f09381e917ebfc1e`. Only EditorPropertyTests uses that changed input and it passed again after cleanup. Selection covered reflected views and transactions plus direct consumers identified by symbol search and affected-test review.

| Target | Passed |
| --- | ---: |
| EditorPropertyTests | 110 |
| AssetDetailCustomizationTests | 3 |
| StaticMeshMaterialTests | 10 |
| SplineTests | 71 |
| WorldTests | 258 |
| ViewportTests | 178 |
| TextureTests | 156 |
| MaterialCompileLifecycleTests | 41 |
| MaterialGraphEditingTests | 115 |

The three project trees at `c344c3ed0` matched the Stage 3 validation tree. Stage 4 changed only the test above and documentation. The Stage 3 all build covers DurinEd and all production consumers. Its four unchanged test targets contribute another 307 passes, including material controls and RoadWeaver. The optional Vulkan water preview comparison remains unverified without the proof directory. No required interaction checks remain open.

### Stage 3 evidence

Map key edits share the ordinary frame coordinator. The retained handle follows successful key changes using a snapshot and a stable row ID. A duplicate leaves the last published key active. A missing key closes the gesture without writing to a replacement row. The real ImGui regression covers Enter, Escape, hiding, duplicate correction, disappearance, deletion or rehash before settlement, a late collision, reuse of the original key by a sibling and one-step Undo/Redo. Searches across Engine, Sandbox and RoadWeaver found no remaining secondary interaction tracker or reconciliation helper.

The reflected Map adapter previously erased through an iterator obtained before insertion. Insertion can invalidate it by rehashing. The adapter now erases by key. A container test forces growth and verifies both mapped values. This shared foundational header change warranted a workspace `all` build.

On 2026-12-14 source tree `81669a5be6c64e6d0ce276f041d17aea56e39cca` based on `e8578dff1` passed the Win64-Debug-DurinEditor all build and 416 direct tests on Windows MSVC x64. Only documentation changed afterward. Named coverage targeted the Map adapter, reflection, view, material interaction and RoadWeaver consumer. Module-based affected selection also included unrelated editor services and rendering. One optional Vulkan water preview comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset.

| Target | Passed |
| --- | ---: |
| CorePropertyValueSnapshotTests | 30 |
| CoreObjectTests | 187 |
| EditorPropertyTests | 109 |
| MaterialEditorInteractionTests | 80 |
| RoadEditorIntegrationTests | 10 |

### Stage 2 evidence

Ordinary and custom widget values now enter the same frame. `MixedWidgetHandoffCommitsTwoEntriesInBothDrawOrders` replaces the Stage 0 characterization. The handoff frame publishes 10 and ab for an outgoing number, or 7 and ab for outgoing text, in either draw order. Both directions emit two Interactive events and one ValueSet for the outgoing edit, then one Interactive and one ValueSet for the incoming edit. Undo and Redo each take exactly two steps.

The view tests also exercise picker-to-integer handoff, zero ID rejection, ID reuse across owners, synchronous command ordering and reporting changes flushed before frame end. Explicit continuous submissions outside ImGui retain synchronous results using target identity. The material parameter model owns deferred values and resolves the color row again by parameter identity. Cancel restores just that color after a sibling override moves. The material model continues to invalidate on published parameter changes.

On 2026-12-14 source tree `a1de8fbb358590ca734f33ef86026b3eb5bf6a3d` based on `fb7a615b1` passed 916 tests on Windows MSVC x64, Win64-Debug-DurinEditor. Only documentation changed afterward. Named targets cover the view, direct submission consumers, material lifecycle and RoadWeaver integration. Module-wide affected selection includes unrelated codecs, Python and rendering tests. The optional Vulkan water preview comparison skipped because `DURIN_WATER_PREVIEW_PROOF_DIR` was unset.

| Target | Passed |
| --- | ---: |
| EditorPropertyTests | 109 |
| MaterialEditorInteractionTests | 80 |
| AssetDetailCustomizationTests | 3 |
| StaticMeshMaterialTests | 10 |
| SplineTests | 71 |
| WorldTests | 258 |
| ViewportTests | 178 |
| TextureTests | 156 |
| MaterialCompileLifecycleTests | 41 |
| RoadEditorIntegrationTests | 10 |

### Stage 1 evidence

The ordinary view checks target and popup identity before accepting an active ID. The frame consumes observations once, closes on failed input and defers reentrant end requests until callbacks return. A failed or interrupted close blocks the incoming proposal. Host teardown discards observations explicitly. The existing custom path still calls this teardown during handoff.

Commit, handoff and Escape keep published previews. Cancel, disappearance, owner replacement, read-only transition and write failure request restoration in PropertyEditor. A closed read-only drag can still report a diagnostic and permit a synchronous handoff. The material parameter adapter retains its existing keep-on-write-failure behavior and permits replacement of a stale parameter after closure. A failed restoration remains a failure.

On 2026-12-14, the source tree `2fceb9186012a0aeef95248ab49bd6352aef742c` based on `73adbc518` passed 686 tests on Windows MSVC x64, Win64-Debug-DurinEditor. Only this plan changed afterward. Named direct targets covered the edited API consumers and material graph instead of unrelated module matches in affected selection.

| Target | Passed |
| --- | ---: |
| EditorPropertyTests | 108 |
| MaterialEditorInteractionTests | 80 |
| MaterialGraphEditingTests | 115 |
| MaterialCompileLifecycleTests | 41 |
| AssetDetailCustomizationTests | 3 |
| SplineTests | 71 |
| StaticMeshMaterialTests | 10 |
| WorldTests | 258 |

The material preview shutdown test initially crashed in a stale TextureCompressor DLL during a cube build. Declaring its dynamic dependency on MaterialEditorInteractionTests rebuilt and deployed the module. Both the isolated shutdown case and full target passed.

### Stage 0 evidence

On 2026-12-14 DevTool affected selection built and passed EditorPropertyTests on Windows MSVC x64, Win64-Debug-DurinEditor, direct host. Tested revision was `b0555131b` plus ReflectedPropertyViewTests.cpp blob `8c09d977c9b2e010da9a5475dd670fa91d7f40e9`. Only plan prose changed afterward. Reproduce with the [native test workflow](../../../Agents/Testing.md) selecting EditorPropertyTests and `FReflectedPropertyViewTests.MixedWidgetHandoffBaseline`.

## Stage 0 baseline

### Consumers and timing

The source and test roots of Engine, Sandbox and RoadWeaver were searched for the view submission and settlement APIs. All direct matches were in Engine.

| Route | Stage 0 behavior and migration constraint |
| --- | --- |
| Ordinary widgets | `SubmitWidgetEdit` queues continuous assignments and returns false. `EndInteractionFrame` supplies the actual change to DetailPanel. An active ID still needs observation on a release with no assignment. Discrete widgets write immediately. |
| Explicit submission | `SubmitPropertyValueEdit` applies synchronously and returns write success, including for continuous callers without an interaction ID. StaticMeshMaterialSlotDetails and MaterialParameterPanelModel propagate the result. FMaterialInstanceEditor captures local overrides and parent by reference and reports selection errors through a borrowed output string. Keep these discrete calls synchronous. |
| Custom widgets | MaterialParameterPanelModel prepares an owned parameter identity and canonical value for `UpdatePropertyValueEdit`. An assignment writes immediately, then `EditInteraction` observes the boundary. An observation without an assignment can end a custom drag. Distinguish acceptance from mutation when deferring these calls. |
| Map keys | `SubmitStructure` borrows current key storage, proposed key storage and the target. Its immediate result advances `MapKeyInteraction` and the change flag. Renaming can reorder traversal. Queue snapshots and resolve the current row before applying. |
| Hosts | DetailPanel settles on normal and skipped table drawing. Level Details deactivates on hidden or unavailable content. Generic asset, texture, material collection, material and material instance toolkits explicitly finish on deactivation. Preserve these paths when no further frame arrives. Save, history actions and editor function execution can require synchronous settlement. |

Direct test consumers include ReflectedPropertyView, ReflectedPropertyEditSession, DetailCustomization, AssetDetailCustomization, EditorFunctionAction, MaterialParameterPanelModel, MaterialPropertyEditing, TextureBuild, Spline, ViewportCustomization and WorldPlay tests. Recheck these callers before changing signatures.

### Historical handoff defects at Stage 0

The test uses Ctrl-click numeric input and a custom text assignment with Commit in the same frame. It then sends Enter to the number. The first run against the intended two-entry history failed. Repeating within the field bounds confirmed the split. The executable baseline asserts these current results, including the defects.

| Outgoing gesture | Number first at frame end | Custom first at frame end | History after Enter, oldest first |
| --- | --- | --- | --- |
| Number | 1, ab | 10, ab | Number 1, text ab, number 10. Three Interactive / ValueSet pairs. |
| Custom text | 5, ab | 7, ab | Text ab, number 7. Text publishes two Interactive events before ValueSet. Number publishes one pair. |

When the number drew first, finishing the custom edit reset `Controls` and dropped the queued number. Enter republished it later. Drawing custom first could close the number gesture before the final number arrived. The replacement regression checks the handoff frame before sending Enter so a later write cannot mask a lost proposal.

Picker Escape accepted the published preview as one undoable change. Explicit Cancel and disappearance restored the previous color with no history entry. Retain these distinctions. The ordinary read-only, destruction, Map identity and multiple-proposal cases passed.

### Decisions for migration

- The outgoing control owns its last valid update. Finish it before the incoming assignment in either draw order. A number changing from 5 through 1 to 10 and custom text changing from empty to `ab` require exactly two Undo steps. In the reverse direction text moves through `a` to `ab` before the number changes to 7. Expect two Interactive notifications then ValueSet for the outgoing edit, followed by Interactive and ValueSet for the incoming one.
- Within the frame coordinator the last eligible incoming proposal wins. Keep the outgoing observation separately even when encountered between proposals. This rule applies to competing continuous proposals only.
- An ordinary drag keeps the last published value on read-only transition or destruction. Explicit host teardown must settle even if drawing stops. Treat an abandoned picker as a restore request, including when its owner becomes read-only. Distinguish explicit host teardown from the control destructor's fallback `Finish(false)`.

## Goal

Make one continuous gesture produce the same values, notifications and Undo history regardless of the property widget entry point or draw order. A view owns one active interaction and one property session. Callers supply widget observations and data edits without managing transaction lifetime.

At the start of the plan [FPropertyView](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyView.cpp) queued ordinary widgets through `SubmitWidgetEdit` and `Controls.EndFrame`. Custom updates and Map key renames could write during drawing and track termination through `EditInteraction` and `ReconcileInteraction`. Switching paths could discard pending observations when `FinishActiveEdit` cleared the frame.

Start with PropertyEditor and migrate its direct consumers. Keep discrete commands synchronous. Leave independent Material Graph sessions, global command arbitration, transaction storage and history budgeting outside this plan.

## Selected Design

- MonaImGui supplies logical widget identity, widget or popup boundary, activity and end signals. Keep editor objects and history out of MonaImGui.
- Extend [TPropertyControlFrame](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyControlFrame.h) as the sole per-view authority for active identity, observations, missing controls and handoff. Match the logical control and target, including owner and property path. A reused ImGui ID alone cannot authorize a write to the previous target.
- Collect optional owned assignments during drawing. At frame end apply the outgoing final value when accepted, finish the old session, revalidate the incoming target and then apply its proposal. A release without a value still ends the gesture. An unchanged observation keeps it alive. Settle pending work before a synchronous command that depends on the edited value.
- Keep `FPropertyControl` (`5f9fc45d6:Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyControl.cpp`) responsible for the handle, preview snapshot, input reentrancy and recording ownership. Begin on the first valid proposal. Distinguish the reason for ending from the decision to keep or restore a value. Report closure and write or restoration errors separately.
- Preserve the [property editing contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md) and [transaction ownership rules](../../../Editor/Architecture/Transactions/Transactors.md). Ordinary Escape, disappearance and owner changes retain the last published value. Picker dismissal accepts, explicit Cancel and abandonment restore. A failed restore reports the failure and keeps the outstanding edit undoable. Never cancel a borrowed recording or finish a replacement recording.

## Implementation Stages

### Stage 0: Characterize PropertyEditor interactions

Entry requires only the current implementation.

- [x] Trace `SubmitWidgetEdit`, `SubmitPropertyValueEdit`, `UpdatePropertyValueEdit`, Map key writes and frame teardown. Inventory consumers across all projects in `Durin.dworkspace`. Identify immediate return-value dependencies, borrowed captures and hosts that skip drawing a view.
- [x] Extend [ReflectedPropertyViewTests](../../../../Engine/Tests/Native/EngineTests/Private/ReflectedPropertyViewTests.cpp) with real view-level handoffs between ordinary and custom controls in both draw orders. Include a last update and an incoming first update in the same frame. Record values, final notifications, Undo order and Redo results.
- [x] Characterize Escape in a picker separately from its Cancel button, read-only transitions, teardown and multiple proposals in one frame. Record the selected behavior for conflicting routes before migration. Preserve documented behavior and identify any failing baseline cases explicitly.

Exit when the plan records a reproducible baseline and expected outcomes for each ambiguous case. Keep known failures visible until fixed.

### Stage 1: Centralize frame settlement

Depends on Stage 0.

- [x] Refine the existing frame coordinator and ordinary widget adapter. Separate settlement of the active session from clearing all observations. Handle missing widgets, explicit ends, target replacement, same-frame changes and failed input through one settlement routine.
- [x] Replace ambiguous cancellation flags at the view boundary with named end reasons and one mapping to keep or restore. Propagate actual change and error results to the host. A deferred finish during input must prevent premature handoff.
- [x] Test identity reuse, no-value release, inactive one-frame changes, failed apply, failed restore and reentrant finish. Verify existing Material Graph users of the shared template retain their behavior.

Exit when ordinary widgets pass the baseline and a failed or deferred finish cannot leave a stale active ID or start a second session.

### Stage 2: Route custom property edits through the frame

Depends on Stage 1.

- [x] Route continuous custom calls and ordinary widgets through the same observation API. Require stable identity for continuous submissions. Keep explicit discrete writes synchronous and settle outgoing edits before executing them.
- [x] Migrate direct callers including MaterialParameterPanelModel and material instance editing. Replace borrowed lambda captures with owned proposals. Re-resolve targets after callbacks. Distinguish proposal acceptance from a published change and consume frame results where dirty state or refresh depends on publication.
- [x] Verify ordinary-to-custom and custom-to-ordinary handoffs in both draw orders, including picker-to-number, same-ID target replacement and a discrete command during a drag.

Exit when both entry points produce equivalent values and notifications, each changed gesture yields one independent Undo step outside an enclosing transaction, and no custom value update needs a second interaction tracker.

### Stage 3: Migrate Map key edits and remove duplicate tracking

Depends on Stage 2.

- [x] Queue owned old and proposed key snapshots with stable row identity. Re-resolve the Map and check uniqueness at application time. Advance the row identity mapping only after a successful rename. Keep draft storage, iterators and stack references out of deferred work.
- [x] Test repeated renames, duplicate rejection, key disappearance, erase or reorder before settlement, Escape and Undo/Redo. Ensure a rejected rename cannot update a different row.
- [x] Remove `FPropertyView::EditInteraction`, `ReconcileInteraction` and continuous write bypasses. Retain only Map-specific identity data. Remove unused shared helpers after verifying all source and test consumers.

Exit when one coordinator handles all continuous paths in FPropertyView and no secondary frame counter or direct Map gesture finalizer remains.

### Stage 4: Verify consumers and finalize contracts

Depends on Stage 3.

- [x] Verify activation without change creates no history, a multi-frame drag emits one final ValueSet, and a picker spans multiple drags. Check restoration inside an outer transaction, external recording replacement, hidden panels and host destruction. Assert no owned recording remains open after settlement.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows for DurinEd, affected consumers and tests across workspace projects. Cover reflected property views, property transactions, affected material controls and any changed shared frame users. Record tested revision, configuration, selection, results and applicability to final inputs.
- [x] Update the [property editing contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md) and [Details view guidance](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md) with the implemented submission, settlement and teardown rules. Validate documentation and record remaining gaps.

Exit when all required cases pass, consumer searches confirm a single continuous path and the owning documents describe the implemented behavior.

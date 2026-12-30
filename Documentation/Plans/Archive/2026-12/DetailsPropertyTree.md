# Details Property Tree Plan

Summary: Move the shared Details property area to a measured Mona tree while preserving editing, filtering, expansion and custom rows in Level and asset editors.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stage 0 baseline on macOS arm64 Debug at `0975c0a93` (source `2b44181fb`). The disposable ViewportTests probes and 18 Details cases passed (`Build/TreeBase3.receipt`). A 585 × 500 camera view contained 361 widgets, 18 numeric/text controls and nine group buttons. With 100 weighted blendables the counts were 5,261 / 118 / 109 at both 585 and 215 wide. Filtering by x gave 142 / 7 / 0, clearing restored the original counts. The static mesh component gave 370 / 11 / 8 at both widths, two cameras 361 / 18 / 9 and the texture cube 28 / 1 / 0. Prior live floor inspection at 585 → 215 → 585 retained all five collision responses, 16-unit wide indentation and flat compact fields. The Level host checks below cover material slots and an initially empty Tags array.

The measured tree probe retained the same draft and focus across queued replacement, reorder and resize. Collapse during drag delivered one cancel. Explicit anchor restoration survived expansion above the viewport. Keep Mona's detach policy, including cancellation of captured drags. Keep the whole-heading button and compact padding in Details. Collection summaries and inline channels belong to the same row as their owner. Opaque custom factories can omit their row, so evaluate them during projection and track their cost separately. The property view and asset toolkit share the presenter. Tab-driven tests must reveal offscreen controls.

The working tree was rebased onto dev at `03d4cfbb6`. The preparation passes used the original renderer. `Build/TreeProjection.receipt` and `Build/TreeBinding.receipt` cover membership and subscription separation. The final presenter uses independent indexes for projection watches and mounted editors. The first layout must sample newly attached attributes. Forms opt into virtual Tab traversal. Existing lists keep their original traversal scope.

The user requires a run without OS dialogs. The macOS main frame calls `ShowWindow` on startup. Acceptance ran in process through the native test host with the real Level Details panel, editor transactions, Mona application, primary and child surfaces, stand-in platform windows and null renderer. This covers layout and routed input. A native desktop launch, compositor output and OS docking gestures remain unverified. The user's saved desktop layout stays untouched.

`Build/TreeHostFinal.receipt` records 22 passing cases including the disposable probes. At 585 × 500 with 100 weighted blendables the tree contained 218 widgets, 11 numeric/text controls and six group buttons. At 215 × 500 it contained 131 / 10 / 1. A single Debug sample of entering x and resizing took 0.86 ms in the view tick and 2.60 ms in root update. Clearing and resizing took 5.47 ms and 4.53 ms respectively. These separate tick and layout samples are diagnostic only. Filtering still visits the candidate properties.

| Weighted blendables | Expanded rows | Projection watches | Mounts / releases over three end–middle–start cycles | Peak editor subscriptions | Settled rows / subscriptions at top |
|---|---|---|---|---|---|
| 100 | 423 | 321 | 153 / 153 | 15 | 13 / 14 |
| 500 | 2,023 | 1,521 | 154 / 154 | 14 | 13 / 14 |

The peak settled range sampled before each resize was 13 rows in both runs. Intermediate measurement passes reached 20 and 21 rows. Both ends held their offsets. The Level floor retained the material slot and five collision channels across 585 → 215 → 585. The deepest label returned from x = 86 to 9 and back to 86. Adding two Tags via pointer and keyboard, undo and redo at 215, intersecting search with Modified and Favorites, clearing, toggling Advanced and category collapse/expand all passed. The restored 22 rows included the previously expanded collision branch. Temporary probes and counters were removed.

The texture diagnostic group measured 77 → 229 → 404 → 77 units as its field count and width changed. Tags removal, replay and closing during a numeric preview passed (`Build/TreeExtra.receipt`). A mounted `FTabManager` exposed deferred reflow after drag release. The view now requests arrangement on the next tick when capture ends. A second 585 → 215 → 585 pass with capture matched the normal transform positions, including x = 12 for all three Y fields at 215. Undo restored the original value (`Build/TreeDock.receipt`). Only the drag case depended on this final tick correction.

Final macOS arm64 Debug evidence covers the working tree based on `03d4cfbb6`. The all-target build linked DurinEditor after shared widget header changes (`Build/TreeBuild.log`, `Build/TreeBuildFinal.log`). Fourteen Engine and Sandbox test targets passed 1,197 cases (`Build/TreeAccepted.xml`, `Build/TreeAccepted.receipt`). The isolated MonaViewportTests run passed all 145 cases with host settings available (`Build/TreeViewportHost.xml`, `Build/TreeViewportHost.receipt`). The sandbox returned a zero macOS double-click interval and reproduced one failure on the original MonaCore code (`Build/TreeDoubleBase.receipt`, `Build/TreePair.receipt`). The successful rerun used the same sources. Later changes only touched DurinEd and its ViewportTests consumer.

## Goal

Build one tree-backed property presenter. Keep the [Details contract](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md), [Level customization](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md) and [editing transactions](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md). Preserve the component tree, toolbar, docking, tabs, styling and public customization workflows.

UE's `SDetailsView::ConstructTreeView` separates child queries, row generation, release and expansion. `SDetailsViewBase` retains filtering and saved expansion. Follow that split. The original [projection](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailTreeNode.cpp) determined membership while creating widgets. Its [binding index](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp) borrowed pointers into retained editors. Both lifetimes now follow explicit projection and release steps.

## Ownership and reuse

| Owner | Responsibility |
|---|---|
| DurinEd layout | Keep property maps, handles, metadata, multi-object intersection, validation and filtered children. Resolve display membership before asking Mona to generate a row. |
| DurinEd view | Assign stable placement IDs, persist expansion by existing paths, manage filter watches, edit settlement and mounted bindings. Keep a compact ID lookup for the published revision. |
| MonaCore | Use [MTreeView](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTreeView.h) with selection disabled for hierarchy, visible order and depth. Use [measured rows](../../../Runtime/Application/MonaWidgets.md#virtual-list-identity-and-data-sources) for scrolling, realization and release. |
| DurinEd rows | Keep DetailRowLayout, shared column sizing, existing factories, reset/menu behavior and responsive controls. Render category and group headings independently from descendants. |

Start with `FMonaTreeItemsSource::Create` from eligible placements. A full filter pass already visits candidates. Reconsider `Bind` only if measurements identify source construction as a bottleneck. Keep one layout graph and one Mona snapshot. Avoid a duplicate mutable tree, a second scroller, a general widget cache or a permanent presenter switch. Virtualization bounds live editors. It does not guarantee constant-time filtering or eliminate property nodes.

## Implementation Stages

### Stage 0: Prove the lifecycle and measure the baseline

- [x] Record the existing Level floor, component, multi-selection and asset Details behavior. Include the same expanded collision branch at approximately 585 and 215 logical units, a long collection, an empty array and a custom material row. Record row counts, live editors, filter work and viewport anchor during scroll and resize.
- [x] Use a disposable measured MTreeView probe with variable-height rows, a focused text draft, a captured numeric edit and a branch above the viewport. Exercise reorder, collapse, rapid queued refresh, width changes and removal during input. Check restoration after layout settles. The fixed-height focus path in `MListView::ResolveOffset` cannot establish measured-row behavior.
- [x] Inventory nullable custom factories, collection headers, inline axes and consumers that assume all controls exist. Decide how to determine custom visibility before realization. Check whether existing arrow styling and whole-header clicks fit MTreeExpander. Keep a Details-specific header when needed.
- [x] Record the evidence, expected offscreen edit policy and any minimal generic fix. Proceed when a surviving visible draft stays intact, removal settles exactly once and measured scrolling is stable. If these fail, isolate the failing Mona behavior and verify a fix before switching the presenter. Remove the probe.

### Stage 1: Separate eligible placements from widget construction

Depends on Stage 0. Keep the existing presenter as the only renderer during this step.

- [x] Split the recursive `GenerateWidgetForTableView` path into membership and construction. Retain search order, hidden conditions, advanced, favorites, modified, permission checks and multi-object intersections. Omit empty groups. Keep filter dependencies observable while rows are collapsed or offscreen.
- [x] Give each placement a stable nonzero view-local ID. Distinguish duplicate placements and array edits. Reuse IDs across filtering and reorder for the same logical editor. Retire replacements even when an index or label is reused. Keep persistence keys separate.
- [x] Treat inline XYZ, shared reset and menu as one row. Fold collection actions into their heading. Preserve nullable factory omission without instantiating every reflected control. If an opaque factory must run to decide presence, bound and document that exception.
- [x] Compare ordered IDs, grouping, visibility and empty states with baseline scenarios. Verify that generating membership alone creates no ordinary editor controls. Search Engine and Sandbox consumers before changing shared interfaces.

### Stage 2: Make editor bindings safe to release

Depends on Stage 1. Exercise release independently of the tree switch.

- [x] Separate projection watches from mounted editor subscriptions. Remove retiring references from observed, pending, live and owner indexes before destroying their storage. Retain pending changes on surviving editors. Read a fresh snapshot on remount.
- [x] Replace stack-borrowed generation arguments with the minimum revision-safe inputs for deferred construction. Guard stale callbacks, target changes and close. Avoid holding raw layout nodes past invalidation. Handle superseded refreshes.
- [x] Exercise commit, cancel, undo, redo, map-key preview, text drafts, picker callbacks and host teardown. Preserve a surviving editor across sibling changes. On release, settle capture and focus using existing edit policy before invalidating callbacks. Verify no orphan transaction, stale write or dangling subscription after queued notifications.

### Stage 3: Switch the shared presenter to MTreeView

Depends on Stage 2. Replace the property scroll box in one cutover.

- [x] Publish parent IDs and expansion together through `RequestTreeRefresh`. Restore the anchor after projection. Keep temporary search expansion separate from saved choices. Apply category actions to all eligible categories, including offscreen ones, without rewriting descendant preferences.
- [x] Enable measured rows. Generate only requested editors. Retain surviving visible controls by ID and update changed payloads explicitly. Release detached controls through `OnRowReleased`. Mona clears row identity before this callback, so keep teardown data on the binding. Reuse a detached shell only when it can be fully rebound.
- [x] Read depth from the tree and apply category offsets in Details. Preserve arrow space, column resizing, reset alignment, inline layout and compact margins. Verify scroll reveal and captured resize. Remove recursive group bodies, manual child reconciliation, derived depth storage and competing expansion state.
- [x] Demonstrate that collapsed descendants create no editors and that repeated end-to-end scrolling does not accumulate live widgets or binding entries. Verify measured height changes at the top, middle and end. Keep any general Mona changes covered by a minimal failing case.

### Stage 4: Verify editor behavior and retire migration scaffolding

Depends on Stage 3. Use the [testing workflow](../../../Agents/Testing.md) and [editor launch workflow](../../../Agents/BuildAndRun.md).

- [x] Run relevant property, viewport, Mona, Level and asset consumer tests. Update tests that traverse offscreen widgets to reveal rows first. Preserve model-only assertions. Validate affected consumers across both workspace projects.
- [x] In the running in-process editor host repeat Stage 0, scroll through a long collection several times and compare generated, mounted and released editors and subscriptions. Increase data size at fixed viewport height. Live ordinary editors must track the visible range, with any exceptions accounted for. Record filter and layout costs separately.
- [x] Check docked and floating wide → narrow → wide, deep Collision responses, Transform, Tags insertion and removal, material slots and a variable-height asset customization. Verify no overlapping rows, missing controls, cumulative scroll drift or reset-column shifts.
- [x] Exercise search plus favorites and modified, clear search, expand/collapse all, toggle advanced and change selection. Verify saved expansion and empty states. Test numeric drag, keyboard edit, color preview/cancel, picker closure, undo/redo and close during editing.
- [x] Restore the user's layout. Remove probes and obsolete paths, update the owning contracts, and record tested revision, settings, results, remaining limitations and evidence locations. Keep reports and raw samples under Build. If cutover fails, revert the cutover as a unit while retaining independently verified preparation.

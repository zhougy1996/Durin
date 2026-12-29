# Details Property Tree Plan

Summary: Move the shared Details property area to a measured Mona tree while preserving editing, filtering, expansion and custom rows in Level and asset editors.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Planning only. The source review used `2b44181fb` and local UE 5.8.4. No prototype, timing or migration acceptance has run. Start with Stage 0. The prior indentation check covers the old presenter only.

## Goal

Build one tree-backed property presenter. Keep the [Details contract](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md), [Level customization](../Editor/Architecture/LevelEditing/LevelEditorDetails.md) and [editing transactions](../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md). Preserve the component tree, toolbar, docking, tabs, styling and public customization workflows.

UE's `SDetailsView::ConstructTreeView` separates child queries, row generation, release and expansion. `SDetailsViewBase` retains filtering and saved expansion. Follow that split. Durin's [current projection](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailTreeNode.cpp) determines membership while creating widgets. Its [binding index](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp) borrows pointers into retained editors. These two lifetime assumptions must change before scrolling can safely retire rows.

## Ownership and reuse

| Owner | Responsibility |
|---|---|
| DurinEd layout | Keep property maps, handles, metadata, multi-object intersection, validation and filtered children. Resolve display membership before asking Mona to generate a row. |
| DurinEd view | Assign stable placement IDs, persist expansion by existing paths, manage filter watches, edit settlement and mounted bindings. Keep a compact ID lookup for the published revision. |
| MonaCore | Use [MTreeView](../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTreeView.h) with selection disabled for hierarchy, visible order and depth. Use [measured rows](../Runtime/Application/MonaWidgets.md#virtual-list-identity-and-data-sources) for scrolling, realization and release. |
| DurinEd rows | Keep DetailRowLayout, shared column sizing, existing factories, reset/menu behavior and responsive controls. Render category and group headings independently from descendants. |

Start with `FMonaTreeItemsSource::Create` from eligible placements. A full filter pass already visits candidates. Reconsider `Bind` only if measurements identify source construction as a bottleneck. Keep one layout graph and one Mona snapshot. Avoid a duplicate mutable tree, a second scroller, a general widget cache or a permanent presenter switch. Virtualization bounds live editors. It does not guarantee constant-time filtering or eliminate property nodes.

## Implementation Stages

### Stage 0: Prove the lifecycle and measure the baseline

- [ ] Record the existing Level floor, component, multi-selection and asset Details behavior. Include the same expanded collision branch at approximately 585 and 215 logical units, a long collection, an empty array and a custom material row. Record row counts, live editors, filter work and viewport anchor during scroll and resize.
- [ ] Use a disposable measured MTreeView probe with variable-height rows, a focused text draft, a captured numeric edit and a branch above the viewport. Exercise reorder, collapse, rapid queued refresh, width changes and removal during input. Check restoration after layout settles. The fixed-height focus path in `MListView::ResolveOffset` cannot establish measured-row behavior.
- [ ] Inventory nullable custom factories, collection headers, inline axes and consumers that assume all controls exist. Decide how to determine custom visibility before realization. Check whether existing arrow styling and whole-header clicks fit MTreeExpander. Keep a Details-specific header when needed.
- [ ] Record the evidence, expected offscreen edit policy and any minimal generic fix. Proceed when a surviving visible draft stays intact, removal settles exactly once and measured scrolling is stable. If these fail, isolate the failing Mona behavior and verify a fix before switching the presenter. Remove the probe.

### Stage 1: Separate eligible placements from widget construction

Depends on Stage 0. Keep the existing presenter as the only renderer during this step.

- [ ] Split the recursive `GenerateWidgetForTableView` path into membership and construction. Retain search order, hidden conditions, advanced, favorites, modified, permission checks and multi-object intersections. Omit empty groups. Keep filter dependencies observable while rows are collapsed or offscreen.
- [ ] Give each placement a stable nonzero view-local ID. Distinguish duplicate placements and array edits. Reuse IDs across filtering and reorder for the same logical editor. Retire replacements even when an index or label is reused. Keep persistence keys separate.
- [ ] Treat inline XYZ, shared reset and menu as one row. Fold collection actions into their heading. Preserve nullable factory omission without instantiating every reflected control. If an opaque factory must run to decide presence, bound and document that exception.
- [ ] Compare ordered IDs, grouping, visibility and empty states with baseline scenarios. Verify that generating membership alone creates no ordinary editor controls. Search Engine and Sandbox consumers before changing shared interfaces.

### Stage 2: Make editor bindings safe to release

Depends on Stage 1. Exercise release independently of the tree switch.

- [ ] Separate projection watches from mounted editor subscriptions. Remove retiring references from observed, pending, live and owner indexes before destroying their storage. Retain pending changes on surviving editors. Read a fresh snapshot on remount.
- [ ] Replace stack-borrowed generation arguments with the minimum revision-safe inputs for deferred construction. Guard stale callbacks, target changes and close. Avoid holding raw layout nodes past invalidation. Handle superseded refreshes.
- [ ] Exercise commit, cancel, undo, redo, map-key preview, text drafts, picker callbacks and host teardown. Preserve a surviving editor across sibling changes. On release, settle capture and focus using existing edit policy before invalidating callbacks. Verify no orphan transaction, stale write or dangling subscription after queued notifications.

### Stage 3: Switch the shared presenter to MTreeView

Depends on Stage 2. Replace the property scroll box in one cutover.

- [ ] Publish parent IDs and expansion together through `RequestTreeRefresh`. Restore the anchor after projection. Keep temporary search expansion separate from saved choices. Apply category actions to all eligible categories, including offscreen ones, without rewriting descendant preferences.
- [ ] Enable measured rows. Generate only requested editors. Retain surviving visible controls by ID and update changed payloads explicitly. Release detached controls through `OnRowReleased`. Mona clears row identity before this callback, so keep teardown data on the binding. Reuse a detached shell only when it can be fully rebound.
- [ ] Read depth from the tree and apply category offsets in Details. Preserve arrow space, column resizing, reset alignment, inline layout and compact margins. Verify scroll reveal and captured resize. Remove recursive group bodies, manual child reconciliation, derived depth storage and competing expansion state.
- [ ] Demonstrate that collapsed descendants create no editors and that repeated end-to-end scrolling does not accumulate live widgets or binding entries. Verify measured height changes at the top, middle and end. Keep any general Mona changes covered by a minimal failing case.

### Stage 4: Verify editor behavior and retire migration scaffolding

Depends on Stage 3. Use the [testing workflow](../Agents/Testing.md) and [editor launch workflow](../Agents/BuildAndRun.md).

- [ ] Run relevant property, viewport, Mona, Level and asset consumer tests. Update tests that traverse offscreen widgets to reveal rows first. Preserve model-only assertions. Validate affected consumers across both workspace projects.
- [ ] In the running editor repeat Stage 0, scroll through a long collection several times and compare generated, mounted and released editors and subscriptions. Increase data size at fixed viewport height. Live ordinary editors must track the visible range, with any exceptions accounted for. Record filter and layout costs separately.
- [ ] Check docked and floating wide → narrow → wide, deep Collision responses, Transform, Tags insertion and removal, material slots and a variable-height asset customization. Verify no overlapping rows, missing controls, cumulative scroll drift or reset-column shifts.
- [ ] Exercise search plus favorites and modified, clear search, expand/collapse all, toggle advanced and change selection. Verify saved expansion and empty states. Test numeric drag, keyboard edit, color preview/cancel, picker closure, undo/redo and close during editing.
- [ ] Restore the user's layout. Remove probes and obsolete paths, update the owning contracts, and record tested revision, settings, results, remaining limitations and evidence locations. Keep reports and raw samples under Build. If cutover fails, revert the cutover as a unit while retaining independently verified preparation.

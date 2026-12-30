# UE Details Architecture Alignment Plan

Summary: Make the filtered Details nodes the direct model for Mona, align node and row interfaces with UE 5.8.4, and remove the parallel placement and presenter layers.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Planning baseline is `a186d3341` on macOS. Implementation has not started. The [previous migration](Archive/2026-12/DetailsPropertyTree.md) established measured virtualization and recorded reference workloads. Its presenter, snapshot format and public APIs are replaceable. Earlier test results are comparison data only.

The current [node interface](../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/IDetailTreeNode.h) exposes generation and projection internals. Layout nodes call back into `MDetailsRows::AssignId`. The presenter copies cells into `FDetailPlacement`, builds a second hierarchy with `FMonaTreeItemsSource::Create`, selects concrete row types, indexes mounted widgets and synchronizes expansion. This splits ownership of a single display item across several objects.

## Goal

Follow UE's data structures, ownership, method names, parameter directions and callback order wherever Durin implements the same behavior. Change published APIs and migrate their callers together. Delete obsolete contracts, tests of obsolete internals and redundant code in the same stages. Preserve user data, editing correctness and observable workflows. Keep the surrounding docking system, tab layout and visual redesign outside this effort.

The desired flow is property nodes and handles → layout declarations → filtered detail nodes → Mona tree → realized table rows. A detail node represents one logical occurrence. A table row represents its mounted controls. The view coordinates the two. MonaCore remains independent of DurinEd.

## UE reference and target interfaces

Use the local `UnrealEngine-5.8.4-release/Engine/Source` checkout. The first six references below are relative to `Editor/PropertyEditor`. Use Durin's C++ types, naming conventions and module exports. The signatures describe the intended operations and lifetime boundaries. Implement only capabilities exercised by a consumer.

| UE source | Durin target and migration |
|---|---|
| `Public/IDetailTreeNode.h` | Keep `IDetailTreeNode` as the consumer API. Match `GetNodeType()`, `GetNodeName()`, `CreatePropertyHandle()`, `GetRow()`, `GetChildren(OutChildren, bInIgnoreVisibility)` and initial collapse queries. Expose standalone widget parts through `CreateNodeWidgets()` where needed. Remove `ProjectRows`, generation contexts and typed editor storage from the interface. |
| `Public/DetailTreeNode.h` | Replace `FDetailLayoutNode` with `FDetailTreeNode : IDetailTreeNode`. Use `FDetailNodeList` for ordered, non-null shared node references, weak parents and weak links back to the view. Implement typed `GetChildren`, `FilterNode(const FDetailFilter&)`, `GetVisibility()`, `ShouldShowOnlyChildren()`, `ShouldBeExpanded()`, `OnItemExpansionChanged(bExpanded, bShouldSaveState)` and `GenerateWidgetForTableView(OwnerTable, bAllowFavoriteSystem)`. Supply one implementation of child enumeration behind the typed and public interfaces. |
| `Private/DetailCategoryBuilderImpl.h`, `Private/DetailItemNode.h` | Make `FDetailCategoryImpl` and `FDetailItemNode` concrete detail nodes. Each item holds its `FDetailLayoutCustomization` and ordered children. The customization describes the applicable `FDetailPropertyRow`, `FDetailWidgetRow`, group or custom builder and advanced/custom flags. Fold the current content variant and duplicate row payloads into this declaration. Keep multi-object intersection and child regeneration in layout generation. |
| `Private/PropertyRowGenerator.h`, `Private/DetailLayoutBuilderImpl.h` | Group per-layout ownership in `FDetailLayoutData` with the builder, property maps and live customization instances where applicable. Move existing state into it once. Provide `FilterDetailLayout(const FDetailFilter&)`, `GetAllRootTreeNodes()` and `GetFilteredRootTreeNodes()`. Both lists refer to the same nodes. |
| `Private/SDetailsView.cpp`, `Private/SDetailsViewBase.h` and `.cpp` | `MDetailsView` constructs the tree and updates property maps. `MDetailsViewBase` owns `DetailLayouts`, `RootTreeNodes`, `DetailTree`, filter state, saved preferences and edit settlement. Match `ConstructTreeView`, `UpdateFilteredDetails`, `OnGetChildrenForDetailTree`, `OnGenerateRowForDetailTree`, `OnRowReleasedForDetailTree`, `OnItemExpansionChanged` and `SetNodeExpansionState`. Remove `MDetailsRows`. |
| `Private/SDetailTableRowBase.h`, `Private/SDetailCategoryTableRow.cpp`, `Private/SDetailSingleItemRow.cpp` | Use `MDetailTableRowBase : MTableRowBase` for common row lifetime, with `MDetailCategoryTableRow` and `MDetailSingleItemRow` for content. Nodes choose the row type. Move controls, menu guards and mounted subscriptions onto the row. Keep shared column sizing and value-editor construction in their respective owners. |
| `Runtime/Slate/Public/Widgets/Views/STreeView.h` and `SListView.h` | Use [MTreeView](../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTreeView.h) and [MListView](../../Engine/Source/Runtime/MonaCore/Public/Widgets/MListView.h) for visible order, depth, expansion, measurement, realization and recycling. UE's `SDetailTree` is a type alias. Use the existing tree directly. |

### Data and signature rules

- Map UE `TSharedRef`, `TSharedPtr` and `TWeakPtr` to Durin's existing ownership types. Require non-null entries in `FDetailNodeList`. Keep the public child list typed to `IDetailTreeNode` and the internal list typed to `FDetailTreeNode`. Both `GetChildren` overloads append in display order and take `bInIgnoreVisibility = false`. Return `FName` from `GetNodeName` and optional shared handles from `CreatePropertyHandle` and `GetRow`.
- Keep `AllRootTreeNodes` and `FilteredRootTreeNodes` on the builder, `RootTreeNodes` on the view and `Children` on the owning item. Match UE's `PropertyRow`, `WidgetDecl`, `DetailGroup` and `CustomBuilderRow` roles within `FDetailLayoutCustomization`. Introduce a custom builder only for an actual dynamic child generator. Keep `EDetailNodeType` for node kind and `ENodeVisibility` for filtering.
- Pass a shared node and the owning table into `OnGenerateRowForDetailTree`. Delegate to the node and return a non-null table row. Pass the released table row to `OnRowReleasedForDetailTree` and the node plus requested state to `OnItemExpansionChanged`. Keep integer IDs and recycled widget arguments inside the Mona callbacks. Avoid new wrapper types solely to reproduce UE spelling.

### Identity and tree binding

UE passes shared node references to Slate. Mona uses integer IDs. Bind the filtered roots through `FMonaTreeItemsSource::Bind`. Keep one view-local ID lookup into live nodes for the published revision. Obtain parent, children and branch information from the same filtered traversal, including flattened object wrappers. Pass a valid item limit covering every reachable occurrence. Translate IDs only at the tree boundary.

Keep an ID stable for a surviving occurrence through filtering and reordering. Duplicate placements need distinct identities. Give a replacement a fresh identity even when an array index or path repeats. Persist preferences by logical path. Refresh mutable labels and favorite state in place. Superseded providers must stop resolving before backing nodes change or die. Publish the next valid source and expansion together, then restore the scroll anchor. A failed publication must leave a coherent view.

### Removal decisions

- Delete `FDetailPlacement`, `FDetailCell`, `FDetailRowProjection`, `FDetailRowContext`, `FDetailRowFactory` and the presenter-specific `AssignId`, `Index`, `Mounted` and `Live` bookkeeping. Keep a single ID lookup as described above. Do not move these structures wholesale into the view.
- Retire the public `GenerateDetailNodes` pass and borrowed generated spans. Replace `FRetainedPropertyRow` copies with node-owned property declarations and handles. Move reusable typed read/write operations to the property editor that needs them. Migrate model-only callers without mounting UI.
- Replace nullable widget construction as a membership test with explicit visibility and availability on the declaration. Migrate material slots, spline controls, diagnostics, functions and multi-object customizations. An eligible row must be constructible on demand. Avoid retaining an offscreen widget solely to determine its presence.
- Remove competing expansion flags and raw widget-to-binding ownership maps. Retain a distinct lifetime for filter dependencies and mounted value subscriptions. Delete compatibility forwarding methods, temporary comparison paths and redundant documentation as each consumer moves.

## Implementation Stages

### Stage 0: Establish the interface and behavior baseline

- [ ] Compare the UE declarations above with Durin headers and call sites across Engine and Sandbox source and tests in [Durin.dworkspace](../../Durin.dworkspace). Record changed signatures, ownership, consumers, deletion points and justified differences here. Include public customizations, test helpers, asset toolkits and Level Details.
- [ ] Record a fresh baseline with the same Debug settings, fixtures, 585 and 215 logical widths and 500-unit viewport height as the previous migration. Capture ordered nodes, allocated editors, mounted rows, subscriptions, filter cost and layout cost separately for 100 and 500 weighted blendables. Include a large custom group and a collapsed branch.
- [ ] Pin down nullable factories, duplicate paths, array reorder, selection changes during queued refresh and editor release during input. Identify existing tests and add only missing observable cases. Exit when every removed contract has a migration owner and an acceptance check.

### Stage 1: Make the detail nodes authoritative

Depends on Stage 0. Stages 1 and 2 are ordered implementation steps. Land them together if the interface break would otherwise require a throwaway adapter. Exercise the node model independently before wiring the view.

- [ ] Introduce the consumer and concrete node interfaces, shared child lists, weak parents, layout data and customization declarations above. Migrate builders, multi-selection, external layouts and model-only consumers. Eliminate the public generation pass and node calls back to concrete presenter widgets. Update the owning interface documentation when these changes land.
- [ ] Put search, Favorites, Modified, advanced visibility and edit conditions into `FDetailFilter` and node filtering. Distinguish `Visible`, `HiddenDueToFiltering` and `ForcedHidden`. A parent match must never expose a forbidden property. Keep excluded dependencies observable when undo or an external change can restore a match.
- [ ] Migrate custom row eligibility and inline declarations. Treat XYZ and its shared reset as one item. Keep array actions on the heading. Check empty arrays, hidden groups, mixed selections and fallback content. Exit when model traversal alone produces the correct hierarchy without creating editor widgets or consulting a presenter.

### Stage 2: Bind the view directly to the node tree

Depends on Stage 1. Cut over the shared Level and asset presenter together.

- [ ] Wire the view callbacks to one measured, nonselectable tree. Resolve items and children from the active node revision. Generate category and item table rows through their nodes. Put row subscriptions and teardown on the actual mounted row. Delete the placement snapshot, presenter and obsolete factory contexts in this cutover.
- [ ] Settle focus, capture, picker previews and transactions before retiring callbacks. Mona clears the item ID before `ResetRow` and release. Use row-owned state for teardown. Reject stale writes after release, queued replacement, object change and close. Verify a remount reads fresh values and a surviving sibling retains its draft.
- [ ] Make the tree authoritative for live expansion. Read `IsItemExpanded` for the current arrow, route input through `ExpandFromInput` and save changes via `SetOnExpansionChanged`. Restore saved paths without replaying user callbacks. Keep search expansion temporary. Batch category operations including offscreen roots while preserving descendants. Hide inert arrows on empty collections. Local inline layout stays inside its row.
- [ ] Verify rapid publication, reordering, scroll anchoring and teardown with pending notifications. Exit when there is one node hierarchy, one scroller, one active expansion owner and no parallel renderer or presenter-maintained map of mounted rows.

### Stage 3: Simplify notifications and close navigation gaps

Depends on Stage 2.

- [ ] Read permission state once per evaluation. Avoid an immediate full permission pass after rebuilding watches when the epoch is unchanged. Keep per-owner invalidation, secondary-owner notifications, live transforms, references and Modified filtering correct. Unsubscribe retiring rows without scanning the full node tree. Measure before adding another index.
- [ ] In MonaCore, verify Tab and Shift+Tab through multiple newly realized disabled, read-only and nonfocusable rows. Continue to the next valid target or leave the scope at the boundary. Stop on replacement, capture or another focus transfer. Verify a one-row viewport and ordinary lists with virtual Tab traversal disabled.
- [ ] Verify bound values on first measurement, captured resize and release without another resize, compact margins, indentation and shared reset alignment. Exit when generic fixes have focused coverage and no Details-specific behavior has entered MonaCore.

### Stage 4: Validate consumers and retire superseded contracts

Depends on Stage 3. Follow the [test workflow](../Agents/Testing.md) and [build and editor workflow](../Agents/BuildAndRun.md).

- [ ] Run affected property, transaction, viewport, Mona, editor shell, Level, asset and Sandbox consumer targets. Include the workspace build when shared virtual interfaces or foundational headers make narrower ABI coverage unreliable. Record the actual target selection and tested revision.
- [ ] Exercise Level and asset editors docked and floating at wide → narrow → wide. Cover nested collision responses, Location/Rotation/Scale, Tags, material slots, variable-height diagnostics, multiple selection and filtered expansion. Check drag, keyboard drafts, map-key preview, color preview/cancel, undo/redo, picker closure and close during editing. Restore the user's layout. Distinguish in-process evidence from native window inspection.
- [ ] Repeat Stage 0 measurements over multiple end–middle–start cycles. Confirm that live ordinary editors track the visible range, releases balance remounts, collapsed branches create no editors and no anchor drift accumulates. Explain material regressions in filtering, layout, memory or custom content before acceptance.
- [ ] Search both projects for removed types, duplicate state and compatibility paths. Update [Property Details Views](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md), [Reflected Property Editing](../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md), [Level Editor Details](../Editor/Architecture/LevelEditing/LevelEditorDetails.md) and [Mona Widgets](../Runtime/Application/MonaWidgets.md) with the implemented ownership and interfaces. Repair links to deleted sources. Remove probes, store raw evidence under `Build/` and record results and remaining UE differences here.

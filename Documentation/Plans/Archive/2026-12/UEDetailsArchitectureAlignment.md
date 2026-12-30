# UE Details Architecture Alignment Plan

Summary: Make the filtered Details nodes the direct model for Mona, align node and row interfaces with UE 5.8, and remove the parallel placement and presenter layers.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stages 0 through 4 are complete. Stage 0 established the Win64 Debug baseline. Stages 1 and 2 share a cutover because the prior presenter required projection methods on the old interface. The [previous migration](DetailsPropertyTree.md) established measured virtualization. Its historical numbers remain comparison data.

The [consumer interface](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/IDetailTreeNode.h) now exposes shared traversal and handles. The [concrete nodes](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailTreeNode.h) own children and generate table rows. The [view](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsTree.cpp) supplies the measured tree with weak provider callbacks and a single occurrence lookup. Search and visibility choose references to the same nodes. The view holds permission and Modified watches independently of mounted rows.

Durin groups the selected builders in FDetailLayoutData so intersection precedes node filtering. Each builder retains its existing property roots and customization state. Mona uses integer occurrence IDs at the tree boundary. Inline axes and collection actions are cells inside a single table row. Only ordinary tree items participate in tree expansion. Live arrows read the tree, while inline visibility uses row-local layout and saved preferences. The handoff to a new source revokes the old provider before reusing the lookup.

DuplicateRowsRetireTogetherWhenSelectionChangesBeforeLayout covers equal-label occurrences and queued replacement. CustomRowsAreRealizedOnlyInsideExpandedViewport checks that a collapsed group of 500 custom rows creates no controls, that expanding it realizes a subset and that closing it retires callbacks. Tab discovery compares weak ownership because an allocator can reuse addresses during scrolling.

Win64 Debug validation on the Stage 1 and 2 change set based on e1233e1d5 passed the workspace build and EditorPropertyTests, EditorObjectTests, ViewportTests, MonaCoreBoundaryTests, MonaViewportTests, EditorOperationTests, MaterialSceneTests, EditorShellTests, EditorHostToolTests and SandboxGameplayTests. These are in-process results. Native window inspection and repeat measurements remain in Stage 4.

### Stage 3 verification

Compared the installed UE 5.8 SDetailsViewBase visibility, read-only and root validation paths with SListView navigation, scroll completion and row release. Durin keeps its property edit epoch and synchronous layout. The view tracks permission changes on the filtered model, including excluded candidates. A single per-node result supplies visibility and editor presentation. Owner notifications still refresh Modified predicates and mounted values. Releasing a row removes only mounted subscriptions. The prior permission subscription lists were replaced by one watched node list. No additional lookup index was needed.

MonaCore continues opt-in sequential navigation after a newly realized row has no focus target. It preserves the enclosing path when the source is recycled. ViewportTests covers one-row navigation in both directions, default list behavior, capture, redirection, source replacement, initial bound text measurement, Modified changes and undo. Transform layout checks cover shared resets, compact margins and reflow after drag release. A disposable nested category probe also verified increasing indentation at 585, 215 and 585 logical units. It depended on fixed hit coordinates and was removed.

Win64 Debug validation on the Stage 3 change set based on d6e9e08ab1 covered the workspace build, ViewportTests, EditorPropertyTests, EditorObjectTests, MonaCoreBoundaryTests and MonaViewportTests.

### Stage 4 verification

Win64-Debug-DurinEditor on 9cd6a991c with the Stage 4 test changes passed build all and all 16 selected targets after probe removal. The targets were EditorPropertyTests, EditorObjectTests, ViewportTests, MonaCoreBoundaryTests, MonaViewportTests, EditorOperationTests, MaterialSceneTests, EditorShellTests, EditorHostToolTests, SandboxGameplayTests, AssetEditorFamilyTests, StaticMeshMaterialTests, MaterialEditorInteractionTests, EditorHierarchyTests, MonaHeadlessTests and EditorShellDesktopTests. Three cases skipped. Monitor transfer requires two displays with different scaling. Two asset deletion cases require directory and file symlink privileges.

In-process coverage includes named collision channels, transform reflow, Tags reorder and replay, material slots, diagnostic search and varying heights, mixed choices, category expansion under filtering, sibling drafts, map-key previews, color cancellation, picker dismissal and undo/redo. PanelHandoffCancelsSliderBeforePointerRelease also closes the view during a second drag and checks capture release, rollback and empty history.

Sandbox showed the Level selection and the floating texture editor. A temporary editor probe selected an actor and resized the actual Level window. The mounted Details surface measured 393 / 195 / 393 logical units docked and 566 / 198 / 566 floating. Selection survived redocking. A separate native host fixture checked component Details (960 / 192 / 960) and the whole texture toolkit (960 / 496 / 960) docked and floating. All 12 host and arrangement checks passed. The fixture used a null renderer and checked geometry only. Restored all six saved configuration files byte for byte. Local evidence lives in Build/DetailsStage4 under LevelNative.log, Native.log, Desktop.log and Repeat.txt.

The Engine and Sandbox audit found no remaining callers of the removed projection and presenter interfaces, parallel mounted-row map or compatibility adapter. UE 5.8 SDetailsViewBase binds the tree directly and SListView drops the item mapping before reset and release. Durin retains integer occurrence IDs, weak provider callbacks, selection intersection before filtering and synchronous Tab navigation. No consumer requires standalone CreateNodeWidgets.

### Stage 4 repeat measurements

Same workload and units as Stage 0. Scroll columns compare median root update time in ms across nine jumps per fixture. Enter and Clear show tick / update in ms.

| Fixture | Width | Enter x | Clear | Stage 0 scroll | Stage 4 scroll |
|---|---:|---:|---:|---:|---:|
| 100 blendables | 585 | 2.96 / 221.88 | 38.24 / 450.73 | 539.1 | 324.1 |
| 100 blendables | 215 | 2.88 / 233.18 | 38.60 / 319.84 | 290.2 | 297.5 |
| 500 blendables | 585 | 9.74 / 214.31 | 189.61 / 402.71 | 328.4 | 373.6 |
| 500 blendables | 215 | 9.52 / 276.77 | 221.23 / 416.59 | 311.8 | 302.0 |
| 500 custom | 585 | 2.04 / 26.83 | 2.46 / 181.91 | 9.6 | 116.4 |
| 500 custom | 215 | 2.18 / 28.12 | 2.53 / 178.03 | 10.0 | 119.4 |
| 500 collapsed | 585 | 2.12 / 26.57 | 2.41 / 25.73 | <0.1 | <0.1 |
| 500 collapsed | 215 | 2.10 / 26.34 | 2.44 / 27.06 | <0.1 | <0.1 |

All 96 samples balanced row creation and release against changes in mounted count. All 24 returns reached offset zero. Reflected node and watch counts matched baseline. Peak live editors and subscriptions stayed at 14 wide and 9 narrow for both sizes. Expanded custom rows made 18 initial factory calls with at most 12 controls live. Collapsed groups kept only the heading mounted and made zero calls. Counts measure live objects only. Heap bytes were not sampled.

The wide 500 blendable scroll median rose about 14% while narrow improved slightly. Counts were stable. Single Debug runs cannot separate timing variation from small layout changes. The larger custom scroll regression tracks repeated construction and layout of captioned buttons. In two additional controls, retaining buttons by occurrence reduced medians to 11.5 / 12.4 ms and fresh buttons without captions took 4.6 / 3.7 ms. Keeping every visited button would extend callback lifetimes and defeat bounded realization. Profile text measurement reuse separately before considering a cache.

### Windows baseline and ownership audit

Reference is the installed UE 5.8.0 CL 53629095. Compared PropertyEditor public node headers, the layout builder and row generator, SDetailsView and SDetailsViewBase. Follow the table below with Durin ownership types. Standalone CreateNodeWidgets has no consumer. The table owner and released row cross the view boundary as shared pointers. No editor types enter MonaCore.

| Existing surface and callers | Replacement owner and checks |
|---|---|
| IDetailTreeNode exposes borrowed children, generation, GetPropertyEditor and ProjectRows. DetailSelection and DetailItemNode use them to intersect owners and group fixed slots. | DurinEd node model and builder own generation, ordered shared lists, property handles, parent links and filtering. Model tests in EditorPropertyTests cover nested filtering, fixed indices, embedded layouts, stale handles and array reorder. DetailRowTestSupport and ReflectedPropertyViewTests must enumerate the model without mounting a view. |
| MDetailsViewBase calls GenerateDetailNodes and MDetailsRows copies placements, mounts editors and tracks bindings. | View owns the active provider and a single occurrence lookup. Rows own edit callbacks and subscriptions. Replace projection and row factories at cutover. Verify duplicate siblings, queued selection changes, cancellation on handoff, remount after scrolling, category expansion and sibling drafts in ViewportTests. |
| Level customizations, asset layouts and toolkits use the builder and CreateDetailView. Function rows can decline when functions are hidden. Material slot intersection can lack a shared array. | Declare eligibility before realization. Validate material and spline controls, component actions, texture and mesh diagnostics, Material Parameter Collection and multi-object layouts. Preserve weak target and write guards. Level and asset consumers share the same tree. |
| FMonaTreeItemsSource holds the provider weakly. RequestTreeRefresh stages one source and expansion set. MListView clears identity before ResetRow. | Keep providers alive through publication, revoke stale revisions before mutation and restore anchors after projection. Use row state for teardown. MonaCoreBoundaryTests covers queued refresh and expired providers. |

The search covered Engine source, plugins, native tests and both Sandbox roots. No direct Sandbox dependency on the deleted contracts was found.

### Win64 Debug measurements

Disposable ViewportTests probe on 7b27d1b02. Raw 96 samples under Build/DetailsStage0/Baseline.txt. Height 500, scale 1. Each workload used three end–middle–start cycles before typing x and clearing. Counts are ordered nodes / expanded rows, initial realized controls / mounted rows and filter watches / mounted value subscriptions. Timings are one tick / root update in ms for each transition, including framework work. Compare like-for-like within this configuration only.

| Fixture | Width | Nodes | Controls | Watches | Enter x | Clear |
|---|---:|---:|---:|---:|---:|---:|
| 100 blendables | 585 | 423 / 423 | 14 / 12 | 321 / 14 | 4.28 / 301.85 | 59.34 / 581.94 |
| 100 blendables | 215 | 423 / 423 | 9 / 4 | 321 / 9 | 4.34 / 235.72 | 53.18 / 366.16 |
| 500 blendables | 585 | 2023 / 2023 | 14 / 12 | 1521 / 14 | 15.97 / 247.85 | 241.56 / 467.98 |
| 500 blendables | 215 | 2023 / 2023 | 9 / 4 | 1521 / 9 | 12.91 / 242.88 | 242.78 / 350.65 |
| 500 custom | 585 | 501 / 501 | 500 / 12 | 0 / 0 | 5.82 / 25.70 | 27.70 / 165.90 |
| 500 custom | 215 | 501 / 501 | 500 / 12 | 0 / 0 | 5.73 / 25.99 | 32.61 / 169.70 |
| 500 collapsed | 585 | 501 / 1 | 500 / 1 | 0 / 0 | 5.81 / 23.97 | 29.04 / 27.33 |
| 500 collapsed | 215 | 501 / 1 | 500 / 1 | 0 / 0 | 5.86 / 25.77 | 27.83 / 26.76 |

The custom column counts actual factory calls. The reflected column counts live cell controls. Both custom fixtures allocated another 500 widgets on clear. This is the regression target for lazy realization.

## Goal

Follow UE's data structures, ownership, method names, parameter directions and callback order wherever Durin implements the same behavior. Change published APIs and migrate their callers together. Delete obsolete contracts, tests of obsolete internals and redundant code in the same stages. Preserve user data, editing correctness and observable workflows. Keep the surrounding docking system, tab layout and visual redesign outside this effort.

The desired flow is property nodes and handles → layout declarations → filtered detail nodes → Mona tree → realized table rows. A detail node represents one logical occurrence. A table row represents its mounted controls. The view coordinates the two. MonaCore remains independent of DurinEd.

## UE reference and target interfaces

Use the local `E:/Programs/Epic Games/UE_5.8/Engine/Source` installation. The first six references below are relative to `Editor/PropertyEditor`. Use Durin's C++ types, naming conventions and module exports. The signatures describe the intended operations and lifetime boundaries. Implement only capabilities exercised by a consumer.

| UE source | Durin target and migration |
|---|---|
| `Public/IDetailTreeNode.h` | Keep `IDetailTreeNode` as the consumer API. Match `GetNodeType()`, `GetNodeName()`, `CreatePropertyHandle()`, `GetRow()`, `GetChildren(OutChildren, bInIgnoreVisibility)` and initial collapse queries. Expose standalone widget parts through `CreateNodeWidgets()` where needed. Remove `ProjectRows`, generation contexts and typed editor storage from the interface. |
| `Public/DetailTreeNode.h` | Replace `FDetailLayoutNode` with `FDetailTreeNode : IDetailTreeNode`. Use `FDetailNodeList` for ordered, non-null shared node references, weak parents and weak links back to the view. Implement typed `GetChildren`, `FilterNode(const FDetailFilter&)`, `GetVisibility()`, `ShouldShowOnlyChildren()`, `ShouldBeExpanded()`, `OnItemExpansionChanged(bExpanded, bShouldSaveState)` and `GenerateWidgetForTableView(OwnerTable, bAllowFavoriteSystem)`. Supply one implementation of child enumeration behind the typed and public interfaces. |
| `Private/DetailCategoryBuilderImpl.h`, `Private/DetailItemNode.h` | Make `FDetailCategoryImpl` and `FDetailItemNode` concrete detail nodes. Each item holds its `FDetailLayoutCustomization` and ordered children. The customization describes the applicable `FDetailPropertyRow`, `FDetailWidgetRow`, group or custom builder and advanced/custom flags. Fold the current content variant and duplicate row payloads into this declaration. Keep multi-object intersection and child regeneration in layout generation. |
| `Private/PropertyRowGenerator.h`, `Private/DetailLayoutBuilderImpl.h` | Group per-layout ownership in `FDetailLayoutData` with the builder, property maps and live customization instances where applicable. Move existing state into it once. Provide `FilterDetailLayout(const FDetailFilter&)`, `GetAllRootTreeNodes()` and `GetFilteredRootTreeNodes()`. Both lists refer to the same nodes. |
| `Private/SDetailsView.cpp`, `Private/SDetailsViewBase.h` and `.cpp` | `MDetailsView` constructs the tree and updates property maps. `MDetailsViewBase` owns `DetailLayouts`, `RootTreeNodes`, `DetailTree`, filter state, saved preferences and edit settlement. Match `ConstructTreeView`, `UpdateFilteredDetails`, `OnGetChildrenForDetailTree`, `OnGenerateRowForDetailTree`, `OnRowReleasedForDetailTree`, `OnItemExpansionChanged` and `SetNodeExpansionState`. Remove `MDetailsRows`. |
| `Private/SDetailTableRowBase.h`, `Private/SDetailCategoryTableRow.cpp`, `Private/SDetailSingleItemRow.cpp` | Use `MDetailTableRowBase : MTableRowBase` for common row lifetime, with `MDetailCategoryTableRow` and `MDetailSingleItemRow` for content. Nodes choose the row type. Move controls, menu guards and mounted subscriptions onto the row. Keep shared column sizing and value-editor construction in their respective owners. |
| `Runtime/Slate/Public/Widgets/Views/STreeView.h` and `SListView.h` | Use [MTreeView](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTreeView.h) and [MListView](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MListView.h) for visible order, depth, expansion, measurement, realization and recycling. UE's `SDetailTree` is a type alias. Use the existing tree directly. |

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

- [x] Remove the unused public child-filter query and decouple the nested filter and custom row tests from pointer reuse and factory counts. The Win64 Debug workspace build, `EditorPropertyTests` and `ViewportTests` passed on the Stage 0 cleanup based on `d81e53b3dd`.
- [x] Compare the UE declarations above with Durin headers and call sites across Engine and Sandbox source and tests in [Durin.dworkspace](../../../../Durin.dworkspace). Record changed signatures, ownership, consumers, deletion points and justified differences here. Include public customizations, test helpers, asset toolkits and Level Details.
- [x] Record a fresh baseline with the same Debug settings, fixtures, 585 and 215 logical widths and 500-unit viewport height as the previous migration. Capture ordered nodes, allocated editors, mounted rows, subscriptions, filter cost and layout cost separately for 100 and 500 weighted blendables. Include a large custom group and a collapsed branch.
- [x] Pin down nullable factories, duplicate paths, array reorder, selection changes during queued refresh and editor release during input. Identify existing tests and add only missing observable cases. Exit when every removed contract has a migration owner and an acceptance check.

### Stage 1: Make the detail nodes authoritative

Depends on Stage 0. Stages 1 and 2 are ordered implementation steps. Land them together if the interface break would otherwise require a throwaway adapter. Exercise the node model independently before wiring the view.

- [x] Introduce the consumer and concrete node interfaces, shared child lists, weak parents, layout data and customization declarations above. Migrate builders, multi-selection, external layouts and model-only consumers. Eliminate the public generation pass and node calls back to concrete presenter widgets. Update the owning interface documentation when these changes land.
- [x] Put search, Favorites, Modified, advanced visibility and edit conditions into `FDetailFilter` and node filtering. Distinguish `Visible`, `HiddenDueToFiltering` and `ForcedHidden`. A parent match must never expose a forbidden property. Keep excluded dependencies observable when undo or an external change can restore a match.
- [x] Migrate custom row eligibility and inline declarations. Treat XYZ and its shared reset as one item. Keep array actions on the heading. Check empty arrays, hidden groups, mixed selections and fallback content. Exit when model traversal alone produces the correct hierarchy without creating editor widgets or consulting a presenter.

### Stage 2: Bind the view directly to the node tree

Depends on Stage 1. Cut over the shared Level and asset presenter together.

- [x] Wire the view callbacks to one measured, nonselectable tree. Resolve items and children from the active node revision. Generate category and item table rows through their nodes. Put row subscriptions and teardown on the actual mounted row. Delete the placement snapshot, presenter and obsolete factory contexts in this cutover.
- [x] Settle focus, capture, picker previews and transactions before retiring callbacks. Mona clears the item ID before `ResetRow` and release. Use row-owned state for teardown. Reject stale writes after release, queued replacement, object change and close. Verify a remount reads fresh values and a surviving sibling retains its draft.
- [x] Make the tree authoritative for live expansion. Read `IsItemExpanded` for the current arrow, route input through `ExpandFromInput` and save changes via `SetOnExpansionChanged`. Restore saved paths without replaying user callbacks. Keep search expansion temporary. Batch category operations including offscreen roots while preserving descendants. Hide inert arrows on empty collections. Local inline layout stays inside its row.
- [x] Verify rapid publication, reordering, scroll anchoring and teardown with pending notifications. Exit when there is one node hierarchy, one scroller, one active expansion owner and no parallel renderer or presenter-maintained map of mounted rows.

### Stage 3: Simplify notifications and close navigation gaps

Depends on Stage 2.

- [x] Read permission state once per evaluation. Avoid an immediate full permission pass after rebuilding watches when the epoch is unchanged. Keep per-owner invalidation, secondary-owner notifications, live transforms, references and Modified filtering correct. Unsubscribe retiring rows without scanning the full node tree. Measure before adding another index.
- [x] In MonaCore, verify Tab and Shift+Tab through multiple newly realized disabled, read-only and nonfocusable rows. Continue to the next valid target or leave the scope at the boundary. Stop on replacement, capture or another focus transfer. Verify a one-row viewport and ordinary lists with virtual Tab traversal disabled.
- [x] Verify bound values on first measurement, captured resize and release without another resize, compact margins, indentation and shared reset alignment. Exit when generic fixes have focused coverage and no Details-specific behavior has entered MonaCore.

### Stage 4: Validate consumers and retire superseded contracts

Depends on Stage 3. Follow the [test workflow](../../../Agents/Testing.md) and [build and editor workflow](../../../Agents/BuildAndRun.md).

- [x] Run affected property, transaction, viewport, Mona, editor shell, Level, asset and Sandbox consumer targets. Include the workspace build when shared virtual interfaces or foundational headers make narrower ABI coverage unreliable. Record the actual target selection and tested revision.
- [x] Exercise Level and asset editors docked and floating at wide → narrow → wide. Cover nested collision responses, Location/Rotation/Scale, Tags, material slots, variable-height diagnostics, multiple selection and filtered expansion. Check drag, keyboard drafts, map-key preview, color preview/cancel, undo/redo, picker closure and close during editing. Restore the user's layout. Distinguish in-process evidence from native window inspection.
- [x] Repeat Stage 0 measurements over multiple end–middle–start cycles. Confirm that live ordinary editors track the visible range, releases balance remounts, collapsed branches create no editors and no anchor drift accumulates. Explain material regressions in filtering, layout, memory or custom content before acceptance.
- [x] Search both projects for removed types, duplicate state and compatibility paths. Update [Property Details Views](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md), [Reflected Property Editing](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md), [Level Editor Details](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md) and [Mona Widgets](../../../Runtime/Application/MonaWidgets.md) with the implemented ownership and interfaces. Repair links to deleted sources. Remove probes, store raw evidence under `Build/` and record results and remaining UE differences here.

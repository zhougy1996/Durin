# PropertyEditor Refactor Plan

Summary: Align Durin's property nodes, handles, Details tree and view lifecycle with UE 5.8 and remove redundant work from idle property refresh.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Stages 0 through 5 passed. [Final measurements](#stage-5-measurements) put Actor at 0.0988 ms and Component at 0.0957 ms across accepted windows. Both medians met the 0.100 ms diagnostic target. Individual windows varied with system activity. See [view ownership](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#mona-view) and [reflected editing](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md) for the implemented contracts. This work is independent of [Mona Slate invalidation](MonaSlateInvalidation.md). That plan owns paint, batching and submission. This plan owns the CPU work inside Details refresh before paint.

At `7f6cbe27b`, the [Stage 2 measurements](MonaSlateInvalidation.md#stage-2-evidence) put idle Actor and Component Details refresh at 0.327 and 0.222 ms in Win64 Debug. Separate instrumented samples under `Build/MonaInvalidation/7f6cbe27b/{actor3,component3}/details.csv` found 23 rows per refresh, 8 and 6 full reads respectively and zero value publications over 600 frames each. Row refresh took about 82% and 78% of the instrumented time. Rotation, mesh references and collision fields dominated. Actor also read Tags and TickGroup. Instrumentation and selection setup differed from the original runs. Use these results to prioritize work and collect fresh acceptance data.

## Goal

Give every inspected property a stable identity shared by handles, validation and presentation. Keep the reflected property tree separate from the filtered Details tree. Let multiple controls read one validated value while preserving direct setters, live previews, mixed values and transaction safety.

Keep the shared implementation in [DurinEd/PropertyEditor](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor) with [public interfaces](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor). LevelEditor and asset editors consume those interfaces and supply selection policy, commands and customizations. Runtime reflection stays independent of editor types. Mona and ImGui consume the same property model. Neither rendering backend owns property validity.

Preserve [reflected editing](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md), [Details views](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md) and [Level Editor Details](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md) throughout migration. Keep Durin's detached proposals, final access checks, history and edit sessions. A cached read never authorizes a write.

## UE source and type mapping

Reference UE 5.8 under `Engine/Source/Editor/PropertyEditor/`. Paths below are relative to that directory. Recheck the corresponding implementation before each stage. Match names, ownership, inheritance and file boundaries where the responsibilities agree.

| UE source | Durin migration |
|---|---|
| `Private/PropertyNode.h`, `PropertyNode.cpp`, `ObjectPropertyNode.*`, `ItemPropertyNode.*` | Move path identity and child discovery out of handle-local targets into `FPropertyNode`. Derive `FComplexPropertyNode` and then `FObjectPropertyNode` for object roots. Use `FItemPropertyNode` for reflected fields and elements. Use `FPropertyNodeInitParams` and `InitNode`. Reserve `FStructurePropertyNode` for independently owned structure roots. Inline struct fields remain items. |
| `Private/PropertyNode.h`, `PropertyNode.cpp` | Replace per-row storage pointer capture in `FRetainedPropertyRefresh::WatchValue` with node-owned `FAddressPair`, `FReadAddressListData`, `FReadAddressList` and `CachedReadAddresses`. Align `GetReadAddress`, `GetReadAddressUncached`, `ClearCachedReadAddresses`, `EPropertyNodeFlags::RequiresValidation`, `EnsureDataIsValid` and `EPropertyDataValidationResult`. |
| `Public/PropertyHandle.h`, `Private/PropertyHandleImpl.*` | Preserve `IPropertyHandle`, `FPropertyHandleBase` and existing array/map interfaces and implementations. Extract `FPropertyValueImpl` for node-backed access. The handle holds the implementation, which refers weakly to its node. Keep `FPropertyEditTarget` as a resolved operation descriptor. |
| `Private/Presentation/PropertyEditor/PropertyEditor.*` | Introduce `FPropertyEditor` as the per-property presentation model connecting a node and handle to typed controls. Keep `FPropertyView` interaction and `FPropertyEditSession` transaction responsibilities distinct. |
| `Public/IDetailTreeNode.h`, `DetailTreeNode.h`, `Private/DetailLayoutBuilderImpl.*`, `DetailCategoryBuilderImpl.*`, `DetailPropertyRow.*`, `DetailItemNode.*` | Retain `IDetailLayoutBuilder`, `IDetailCategoryBuilder`, `IDetailCustomization` and `FDetailWidgetRow`. Migrate `FDetailLayoutBuilder` to private `FDetailLayoutBuilderImpl` and nested `FCategory` to `FDetailCategoryImpl`. Split row declarations (`IDetailPropertyRow`, `FDetailPropertyRow`) from visible items (`IDetailTreeNode`, `FDetailTreeNode`, `FDetailItemNode`). Retire duplicate retained row traversal. |
| `Public/IDetailsView.h`, `PropertyEditorModule.h`, `Private/IDetailsViewPrivate.h`, `SDetailsViewBase.*`, `SDetailsView.*` | Keep `IDetailsView` and `CreateDetailView`. Extract common view operations behind `IDetailsViewPrivate`. Use `MDetailsViewBase` and `MDetailsView` for Mona widgets following Durin's widget prefix. Move generic form ownership out of `FMonaDetails`. Keep a thin Level Editor host and an ImGui adapter. |

Use a real module boundary before adopting `FPropertyEditorModule`. Keep the existing DurinEd factory while it owns registration. Do not add empty UE types, compatibility aliases or unsupported property kinds for name coverage. Record any remaining differences with their ownership rationale.

## Implementation Stages

### Stage 0: Trace consumers and lock down behavior

- [x] Inventory Engine and Sandbox source and tests from `Durin.dworkspace`. Trace standalone handles, customized layouts, aggregated component owners, multi-selection and both hosts. Record public type consumers and the dependency direction for each migration.
- [x] Resolve root lifetime for standalone handles that outlive their factory call, shared root reuse across embedded layouts and teardown order for active gestures. Document the owner of each strong reference and test stale handles after view replacement.
- [x] Establish functional fixtures and the measurement procedure below. Separate address resolution, permission checks, typed reads, display formatting and publications. Capture names at construction to avoid resolving paths inside a probe.
- [x] Exit with a reviewed ownership diagram, type migration inventory, baseline counts and reproducible Actor, Component and empty-selection cases.

### Stage 1: Establish the property node tree

- [x] After Stage 0, implement root and item nodes, weak object identity, parent links and lazy children. Key paths by actual owner set, reflected member, selector and storage leaf. Preserve distinct projected channels, duplicate labels, map key identity and per-object ordering.
- [x] Bind factories, child handles and layout property lookup to the same tree. Make independent view lifetimes explicit. First use uncached resolution as the correctness reference.
- [x] Exit when repeated lookup shares nodes within its root, independent views cannot leak state and removed objects or replaced children invalidate outstanding access safely.

### Stage 0 and 1 evidence

The pre-refactor baseline above also includes a 0.007 ms empty reference in `Build/MonaInvalidation/d8a085374/emptyhit1/review.csv`. The same directory holds `actorhit1` through `actorhit3` and `componenthit1` through `componenthit3` under the revision folder. These are diagnostic samples. No post-refactor timing claim is made for the uncached tree. For subsequent probes, record field identities at construction. Count path resolutions inside permission checks and typed reads separately, time display formatting inside the reference binding and count actual publications. Report nested spans separately to avoid double counting. The earlier probes included formatting in typed reads.

The Engine and Sandbox source/test inventory found production consumers in DurinEd, LevelEditor, MaterialEditor, TextureEditor and DurinPython. No Sandbox source or test migration was required. DurinEd owns reflected identity. LevelEditor supplies the embedded component layouts and selection order. Material and texture tools consume view, draft or layout APIs. Python uses a standalone operation target. ImGui retains its immediate interaction path through `FPropertyView`. Mona projects the layout's handles. The generic view and presentation migrations remain in Stages 3–5.

```text
Details layout + embedded layouts -> shared FRootPropertyNodeList
  -> FObjectPropertyNode per actual owner -> FItemPropertyNode -> lazy children
Standalone binding -> object root
View binding --weak--> root list and item
Item --weak--> parent and object root --weak--> DObject
Array/map adapter -> ordered bindings --weak--> container items -> elements
```

Checked UE 5.8 `FPropertyNode::DestroyTree`, `FObjectPropertyNode::InternalInitChildNodes`, `FPropertyValueImpl::GetChildNode` and both collection `GetElement` implementations. Replaced the adapter-capturing revision callback with strong node children and weak container references. Structural changes retire elements even when count stays constant. Durin composes ordered single-owner roots to preserve multi-object validation and rollback. The active map key writer follows a private path after a successful rename. Independent property-only exports keep the root alive while ordinary view bindings expire. Settle the active gesture before releasing rows and layouts. See [property node lifetime](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#property-node-lifetime).

Win64 Debug, `a9f4f7dfa` plus this change. All 15 ordinary targets passed in `Build/.agent-state/logs/20261226-203919-131410-56456-ctest.log`. This covered the five targets below plus PythonReflectionIntegrationTests, EditorShellTests, EditorHostToolTests, MaterialEditorInteractionTests, MaterialGraphEditingTests, MaterialEditingPersistenceTests, SplineTests, WorldTests, TextureTests and EditorOperationTests. MaterialSceneVulkanTests compiled for the shared edit target ABI. GPU execution was outside this change. New fixtures cover node reuse and isolation, projected channels, fixed slots, embedded owners, stale view access, independent row lifetime, adapter release and element retirement. Existing GC, rename, history and multi-selection assertions passed unchanged.

### Stage 2: Move validation and read addresses into nodes

- [x] After Stage 1, follow UE's `EnsureDataIsValid` and `GetReadAddress` paths. Cache only proven stable storage. Validate owner generation before dereference. Propagate validation requirements through dynamic ancestors and keep unsupported accessors on live resolution.
- [x] Distinguish valid data, invalid owners, changed properties, changed container size and rebuilt children. Clear descendant addresses before replacement, reallocation, map rekey, replay or reinstancing. Cover same-size replacements and reordered elements. Rebuild affected branches after traversal.
- [x] Exit with cached and uncached parity for single and mixed selections, direct writes, owner retirement, array relocation, map mutation, undo and redo. Verify stable inline paths reuse addresses without treating unchanged addresses as unchanged values.

### Stage 2 evidence

Reviewed UE 5.8 `PropertyNode.cpp` flag propagation, `GetReadAddress`, recursive clearing and `EnsureDataIsValid`, `ObjectPropertyNode.cpp` uncached resolution and `SDetailsViewBase::Tick`. Durin retains one address per root and compares live values across ordered bindings. The read tuple preserves the container, descriptor and physical index. Dynamic descendants always resolve live. The scalar watch now owns only the comparison sample. [Read addresses and validation](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#read-addresses-and-validation) describes eligibility and invalidation. Direct same-count reorders still need structural notifications.

Win64 Debug, `c78613b94` plus Stage 2. The same 15 ordinary targets passed in `Build/.agent-state/logs/20261226-205152-715180-59464-ctest.log`. MaterialSceneVulkanTests compiled without GPU execution. Fixtures cover initial and repeated reads, setter changes, mixed values, owner collection, reinstancing with a still-live owner, recursive undo/redo invalidation, relocation, resize, same-size moves, rehash and key changes. A silent resize reports once and retires its branch after traversal.

Idle diagnostics under `Build/MonaInvalidation/c78613b94-property2/` used the settings below. The local harness selected at tick 150 through the selection set and verified the owner and component at ticks 350 and 1045 outside the timed interval. Each run passed MonaReview idle-mona at frame count minus 610, with 600 focused frames, fixed extents and stable paint counts. System CPU medians ranged from 14% to 18.5%. These timings are CPU diagnostics only.

| Selection | Runs | Median by run (ms) | Median (ms) | Median p95 (ms) |
|---|---|---|---|---|
| Graybox_Floor | actor1–3 | 0.3195, 0.3581, 0.2931 | 0.3195 | 0.7075 |
| DStaticMeshComponent | component1–3 | 0.2676, 0.2787, 0.2709 | 0.2709 | 0.6013 |
| Empty | empty1–3 | 0.0047, 0.0048, 0.0050 | 0.0048 | 0.0075 |

The selected cases remain above the diagnostic target. Component was slower than the historical 0.222 ms reference. The earlier click-driven selections produced 186/182 paint items versus 185/184 here. Load and input setup differ. Do not infer a revision speedup from those samples.

A separate diagnostic executable used the same Stage 2 sources with a temporary read-cache switch. Alternating two pairs per selection gave Actor 0.2865 / 0.2958 ms cached and 0.5042 / 0.4783 uncached. Component measured 0.2960 / 0.2564 cached and 0.4289 / 0.3992 uncached. See `actorcached1–2`, `actoruncached1–2`, `componentcached1–2` and `componentuncached1–2` under the same sample root. Bypass forces full resolution even for scalar watches. This isolates reuse within Stage 2 and cannot stand in for a Stage 1 build. Both temporary hooks were removed and DurinEd and LevelEditor rebuilt from the tested sources.

### Stage 3: Share handle reads and presentation samples

- [x] After Stage 2, route typed reads and edit-state queries through `FPropertyValueImpl`. Share resolution within a passive refresh and invalidate it on mutation or reentrancy. Keep writes, proposal callbacks and publication on fresh validation. Exercise invalidation of `CanEditChange`, edit conditions and hidden-row recovery.
- [x] Sample a quaternion once for Roll, Pitch and Yaw while retaining preview, equivalent-angle and reset behavior. Compare reference identity, availability and short names. Resolve full paths on demand for reference actions. Cover rename, outer changes, unload, expired weak references and soft paths.
- [x] Give collection summaries, collision fields, names and tick settings cheap comparisons wherever storage permits. Retain a live fallback for silent mutations. Remove superseded `WatchValue` rules as their consumers migrate.
- [x] Exit when unchanged rotation shares one underlying sample, unchanged mesh references avoid path formatting, and direct setters and gizmos update on the next refresh. Verify read counts and zero redundant publications in both fixtures.

### Stage 3 functional evidence

Reviewed UE 5.8 `FPropertyValueImpl::GetValueData`, `FPropertyNode::IsEditConst`, `InvalidateCachedState`, `SDetailsView::OnPostUndoRedo`, `FComponentTransformDetails::Tick` and `SPropertyEditorAsset::OnGetAssetName` / `GetValue` / `OnGetToolTip`. The agreed label policy follows UE for loaded objects and Actors. Durin reads the current path during Copy and Browse and retains its existing unload and weak-expiry indicators. An Outer-only change leaves the short label intact. No new global path revision was retained.

Durin uses one edit-state epoch across owners because `CanEditChange` can consult a related object. UE also has node-local invalidation and a policy epoch. Durin conservatively retires unrelated cached permissions on a reflected edit. [Edit conditions and defaults](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-conditions-and-defaults) describes the caller contract. Sessions validate live targets independently of typed widget support.

Win64 Debug at `06381b548` plus these changes. All 22 ordinary targets passed in `Build/.agent-state/logs/20261226-220414-567006-66020-ctest.log`. This adds CoreObjectTests, CorePropertyChangeTests, CoreObjectReplacementTests, CoreTransactionContractTests, PackagePersistenceTests, AssetPackageReloadTests and MaterialPackageTests to the Stage 2 selection. LevelEditor and MaterialSceneVulkanTests built in `Build/.agent-state/logs/20261226-220452-504564-12788-cmake.log`. No GPU qualification was run. Fixtures cover permission reuse and invalidation, stale write rejection, cross-owner changes, condition recovery, equivalent rotations, case-only renames, moving targets, current path copy, Actor labels, soft unload and weak expiry.

### Stage 3 measurements

Win64 Debug at `8b32481e9` using the settings under [Validation and evidence](#validation-and-evidence). Raw runs and `summary.csv` are under `Build/MonaInvalidation/8b32481e9-property3/`. The same selection harness as Stage 2 selected at tick 150 and verified at 350 and 1045. Each ordinary run passed MonaReview `idle-mona` starting at frame count minus 610, with 180 warm-up and 600 contiguous focused idle frames. The checks verified 192 DPI, fixed client and scene extents, and constant paint counts of 185, 184 and 113 respectively. Discarded `actor2` for lost focus. System CPU medians were 12.45–22% for selected runs and 13–30.25% for empty runs. These are panel CPU diagnostics only. No GPU or FPS qualification was attempted.

| Selection | Runs in order | Per-run median / p95 (ms) | Median of medians (ms) | Median of p95s (ms) |
|---|---|---|---:|---:|
| Actor | actor1, actor3, actor4 | 0.1172 / 0.1731, 0.1138 / 0.1857, 0.1181 / 0.1647 | 0.1172 | 0.1731 |
| Component | component1–3 | 0.0967 / 0.1690, 0.0824 / 0.1185, 0.0984 / 0.1427 | 0.0967 | 0.1427 |
| Empty | empty1–3 | 0.0049 / 0.0076, 0.0052 / 0.0081, 0.0080 / 0.0134 | 0.0052 | 0.0081 |

The selected medians were 63.3% and 64.3% lower than the recorded Stage 2 results with the same layout. These are separate runs under varying load. Component met the 0.100 ms diagnostic target in all three runs. Actor exceeded it in all three.

Separate `actorwork1` and `componentwork1` probes each recorded 900 consecutive stable traversals of 23 rows. Each had two typed reads including one quaternion, zero edit-state cache misses and zero hard-reference label formats. No invalidation or publication occurred. `work.csv` columns are rows, typed reads, quaternion reads, hard-reference label formats, invalidations including publication, storage comparisons, fallback reads, valid traversal and edit-state misses. Actor had 17 storage comparisons and two fallback reads. Component had 18 and one. In `work.csv.times` the Actor Tags summary was the largest single row at 20.8 µs median.

Separate `actorphase1` and `componentphase1` runs recorded 600 samples in `work.csv.phases`. Actor / Component median microseconds were 57.5 / 45.0 for row refresh, 14.7 / 7.8 for root validation, 15.1 / 16.4 for history and setup, 9.4 / 10.7 for view and component checks, 15.9 / 17.5 for search and custom refresh, and 0.4 / 0.3 for reference pickers. Instrumented medians are independent and do not sum to ordinary timing. The selected-view gap is concentrated in rows and root validation. Both `EnsureDataIsValid` and the Tags summary read the live container count. Consider sharing a validated count for one passive traversal, expiring it on mutation or reentry. Preserve silent resize detection.

The earlier functional results apply to unchanged shipping sources. Temporary instrumentation and automatic selection were removed. DurinEd and LevelEditor rebuilt successfully in `Build/.agent-state/logs/20261226-221146-669646-4256-cmake.log`.

### Stage 4: Separate the Details tree from reflected data

- [x] After Stage 3, migrate layout, category, row and tree types together with customization signatures, including `FinalizeDetails`. Replace public concrete builder dependencies with the appropriate interfaces. Keep implementations private.
- [x] Project the same tree into Mona and ImGui. Preserve custom row order, search, expansion, reset, hidden members, multi-object differences, external component roots and material-slot pickers. Retire parallel traversal and duplicate row state once consumers move.
- [x] Exit when filtering or collapsing rows preserves unaffected property nodes and edit identity, and both hosts pass ordering, search, customization and owner-lifetime tests.

### Stage 4 measurements

Win64 Debug at `b60f9ba99` plus Stage 4. UE 5.8 `FDetailLayoutBuilderImpl::FilterDetailLayout`
and `FDetailItemNode::GenerateChildren` separate visibility from declarations.
Durin uses layout-owned nodes and borrowed child spans. Mona and ImGui share
`WalkDetailTree`. Fixed slots retain the member handle and explicit slot index
for the shared collection header. LevelEditor supplies host services through
`CreateLevelDetailLayout` and embedded layouts share the parent property roots.

All 15 Stage 0 targets passed in `Build/.agent-state/logs/20261226-222356-695648-60696-ctest.log`.
The nested category test checks the same item, member handle and edit node
after hiding and restoring a fixed slot alongside a custom row. After removing
the selection harness and probes, DurinEd, LevelEditor and MaterialSceneVulkanTests
built in `Build/.agent-state/logs/20261226-222837-535050-65996-cmake.log`.

Raw samples and `summary.csv` are under `Build/MonaInvalidation/b60f9ba99-property4/`.
Used the [validation settings](#validation-and-evidence) and Stage 3 selection ticks.
Each accepted window passed MonaReview `idle-mona` with 180 warm-up and 600 focused
frames. Rejected `actor1` for focus loss. Paint items stayed at 185, 184 and 113.
System CPU medians ranged from 14.5% to 20.1% for selected windows and 16.4% to
27.3% for empty windows. These are panel CPU diagnostics only.

| Selection | Runs | Per-run median / p95 (ms) | Median of medians (ms) | Median of p95s (ms) |
|---|---|---|---:|---:|
| Actor | actor2–4 | 0.1293 / 0.2122, 0.1320 / 0.1905, 0.1300 / 0.1905 | 0.1300 | 0.1905 |
| Component | component1–3 | 0.0917 / 0.1275, 0.0877 / 0.1235, 0.1029 / 0.1769 | 0.0917 | 0.1275 |
| Empty | empty1–3 | 0.0074 / 0.0130, 0.0061 / 0.0100, 0.0063 / 0.0097 | 0.0063 | 0.0100 |

Actor rose 0.0128 ms from Stage 3. Component fell 0.0050 ms. Separate runs
under varying load cannot establish causality. In `actorwork1` and `componentwork1`,
900 stable traversals each matched Stage 3 counts in `work.csv`. Each visited
23 rows, made two typed reads including one quaternion, and recorded zero
edit-state misses, hard-reference formats, invalidations or publications.
Actor had 17 comparisons and two fallbacks. Component had 18 and one.
Median instrumented row totals in `work.csv.times` were 62.3 and 42.2 µs
(previously 62.2 and 40.5). Actor Tags accounted for 21.7 µs.

The separate 600-sample `actorphase1` and `componentphase1` probes recorded
Actor / Component medians in `work.csv.phases` of 72.75 / 46.9 µs for rows,
20.45 / 8.7 for root validation, 18.6 / 16.7 for history, 11.7 / 12.1 for view
checks, 20.15 / 18.4 for search and custom refresh and 0.4 / 0.4 for pickers.
These medians come from instrumented runs and cannot be added to ordinary timing.
The passive path does not walk the layout tree. Stage 5 should check the repeated
Tags count read across validation and row refresh, keeping silent resize detection,
and repeat the timing before closing the Actor target.

### Stage 5: Centralize Details view refresh and verify acceptance

- [x] After Stage 4, follow `SDetailsViewBase::Tick` for deferred actions, root and external-root validation, layout updates and teardown. Move reusable view behavior into DurinEd. Keep selection, locking and workspace commands in LevelEditor. Avoid repeated whole-view checks within one passive traversal while retaining action-time guards.
- [x] Migrate remaining consumers, remove obsolete adapters and audit public headers and dependency edges. Confirm that history, read-only transitions, focus loss, cancellation and view destruction settle edits exactly once.
- [x] Complete the checks below, record remaining UE differences and publish lasting contracts in the owning editor documentation. Close only with evidence for the final relevant inputs.

### Stage 5 measurements

Win64 Debug, `e0a1ec3f8` plus Stage 5. Compared UE 5.8 `SDetailsViewBase::Tick`,
`UpdatePropertyMaps`, `SDetailsView::SetObjects` and teardown with the retained
view. Durin keeps the host's explicit tick, transaction handoff and command list.
Each layout's root list includes external owners. LevelEditor supplies object order,
selection, locking and the component header. DurinEd owns the retained view and
depends privately on EditorStyle for its icons. The immediate `IDetailsView`
and its callers remain independent because ImGui Details is planned for removal.
The retained overload returns `IMonaDetailsView`. No Sandbox consumer needed edits.

All 15 Stage 0 targets passed after restoring production sources in
`Build/.agent-state/logs/20261226-224855-019492-60188-ctest.log`. Coverage includes
nested deferred actions, cancellation on a read-only transition during capture,
close with pending actions, silent array resize, history, selection changes,
capture loss, Escape and destruction. DurinEd, LevelEditor and MaterialSceneVulkanTests
built in `Build/.agent-state/logs/20261226-224930-058430-62540-cmake.log`.
No GPU tests or FPS comparison were run.

Raw data and `summary.csv` are under `Build/MonaInvalidation/e0a1ec3f8-property5/`.
Used the [validation settings](#validation-and-evidence), Stage 3 selection ticks
and MonaReview `idle-mona`. Each accepted run had 180 warm-up frames and 600
consecutive focused idle frames at 192 DPI, with 185 / 184 / 113 paint items.
After contention during `component1` (85.3% median system CPU, 100% peak,
0.3267 / 0.7842 ms), applied a load screen to all ordinary runs, excluding
median system CPU above 30% or peak at least 80%. Only `component1` hit it.
MonaReview rejected `component2` for an unstable scene or surface. Kept the
remaining first batch and repeated three interleaved runs per selection
under steadier load. Selected run CPU medians were 13.6–24.7% in the first
batch and 12.9–14.5% in the repeat.

| Selection | Runs | Per-run median / p95 (ms) | Median of medians (ms) | Median of p95s (ms) |
|---|---|---|---:|---:|
| Actor | actor1–5 | 0.1576 / 0.2222, 0.1600 / 0.2237, 0.1009 / 0.1584, 0.0955 / 0.1815, 0.1162 / 0.1995 | 0.1162 | 0.1995 |
| Component | component3–5 | 0.1014 / 0.1532, 0.1079 / 0.1959, 0.0948 / 0.1470 | 0.1014 | 0.1532 |
| Empty | empty1–5 | 0.0137 / 0.0249, 0.0089 / 0.0197, 0.0110 / 0.0179, 0.0102 / 0.0165, 0.0106 / 0.0200 | 0.0106 | 0.0197 |
| Actor | actor6–8 | 0.0943 / 0.1372, 0.0966 / 0.1394, 0.0961 / 0.1445 | 0.0961 | 0.1394 |
| Component | component6–8 | 0.0940 / 0.1467, 0.0881 / 0.1199, 0.0966 / 0.1484 | 0.0940 | 0.1467 |
| Empty | empty6–8 | 0.0089 / 0.0132, 0.0086 / 0.0126, 0.0099 / 0.0158 | 0.0089 | 0.0132 |

Across all accepted windows, median / p95 aggregates were Actor 0.0988 / 0.1700 ms
(8 runs), Component 0.0957 / 0.1477 ms (6) and empty 0.0100 / 0.0172 ms (8).
Actor fell 0.0312 ms from Stage 4. Component rose 0.0040 ms, close to the
0.0038 ms increase in the empty reference. The selected-minus-empty difference
for Component was 0.0857 ms versus 0.0854 ms. Empty includes host dispatch,
deferred work checks and selection validation. Different load and run counts
limit attribution. The diagnostic target applies to medians, not every frame.

Separate `actorwork1` and `componentwork1` probes recorded 900 stable passes each.
The last `work.csv` column adds validated array count reuses to Stage 3's columns.
Actor / Component visited 23 / 23 rows, compared 17 / 18 storage samples,
made two typed reads including one quaternion each and one fallback each.
Actor reused the Tags count once per pass, removing its second fallback.
Both had zero passive publications, invalidations, hard-reference formats and
edit-state misses during the stable passes. The Tags row took 0.7 µs in
`work.csv.times` versus 21.7 µs previously. The Actor probe encountered high
load, so use these timings only for attribution.

Separate `actorphase1` and `componentphase1` probes each recorded 600 samples
in `work.csv.phases`. Median Actor / Component times in µs were 18.8 / 19.5
for setup and history, 7.5 / 8.3 for selection and header, 16.2 / 8.5 for
layout and root checks, 35.45 / 39.6 for passive rows, 10.2 / 10.75 for search
and custom rows, and 0.3 / 0.3 for pickers. Phase boundaries changed with the
view migration. Do not sum these medians or substitute them for ordinary runs.
Temporary probes and automatic selection were removed. The subsequent change
to the read-only drag test did not affect the sampled editor.

## Validation and evidence

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Select affected targets per stage. Cover node and handle behavior in `EditorPropertyTests` and `EditorObjectTests`, customization in `AssetDetailCustomizationTests`, selection and retained interaction in `ViewportTests`, and material controls in `StaticMeshMaterialTests`. Add consumer targets identified in Stage 0. Check every changed public symbol across both projects and compile affected consumers. Expand coverage if a shared ABI change prevents bounded validation.

Use the current Win64 Debug editor, GrayboxStage15, 3200 × 1900 client, 200% scale, 2425 × 1612 scene, uncapped with VSync off. Keep Outliner at the top, search empty and expansion fixed. Verify empty selection, Graybox_Floor Actor and its StaticMeshComponent. For each case collect three valid windows with at least 180 warm-up and 600 consecutive focused idle frames. Reject selection changes, rebuilds, lost focus and layout drift. Record load and separate instrumented attribution from ordinary MonaReview `details_ms` timing.

Report per-run median and p95, median of run medians, work counts, revision, configuration and retrievable raw sample locations under `Build/`. Aim for less than 0.100 ms median per selected view. Treat this as a diagnostic target pending Stage 0 calibration. Investigate misses and document residual work before closure. Require functional parity, reduced repeated work and no unexplained timing regression. Keep GPU, frame rate and first-open costs separate.

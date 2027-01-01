# Mona Widgets

Summary: MonaCore retains widget geometry and logical paint output per surface and routes input through the same tree.

Modules: MonaCore, Mona, MonaRHIRenderer

Last reviewed: 2027-01-01

## Ownership and window modes

An application-thread [FMonaWidgetRoot](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetRoot.h) holds one shared content widget. Panels own ordered children and compound widgets own one slot. Traverse `GetChildren()` with `FMonaChildren::Num()` and `GetChildAt(index)` in slot order. Copy the shared pointer before removing a child if it must stay alive. Each [MWidget](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) tracks its parent weakly and its root separately. Detach before moving a subtree between roots. Internal child links survive detachment. A native window can be the root content but cannot occupy a child slot.

[MWindow](../../../Engine/Source/Runtime/Mona/Private/Widgets/MWindow.cpp) owns a single content slot. The application prepares and submits mounted surfaces. Editor previews use [retained viewport images](../Rendering/Pipeline/ViewportRendering.md#retained-image-lifetime). A root produces logical boxes and image references without starting an application, backend or GPU.

## Dock layout values

### Identity and placement authority

A tab's stable `FKey` comprises its registration scope, panel ID and
instance. Singleton keys have an empty instance. Repeatable panels require
an instance. `FProfile::Scope` identifies the containing layout.
`RegistrationScope` uses its declared `GlobalScope` for Nomad tools and
the local scope for other roles. An empty global scope keeps a profile
isolated. A profile whose scope matches its nonempty global scope owns
the global wells. Only that profile accepts Major registrations.

`FProfile::FindPanel` resolves the descriptor by scope and name.
`PrepareRestore` applies the same identity rules, rejects duplicates
across hidden and open entries and repairs selection after pruning missing
local providers. A known panel under the wrong scope is invalid. The
designated `MainTab` must remain in the primary area. A global layout
cannot contain split nodes. Saved keys carry no role or placement grants.

`FProfile::Admit` evaluates a placement using the registered role and
facts supplied by Mona. It rejects a target inside the source, removal
of the last primary tab and movement or closure of the main tab.
Required panels may move but cannot close. Global Major and Nomad tabs
can join a tab well or float. They cannot dock on the body of a global
stack. Local panels, documents and eligible Nomads can also stack on
the body and split locally. `bDocumentTabs` only controls presentation.
`bAllowTabDrag` can suspend gestures for the whole profile.

`FTabManager::CanDock` checks live targets for preview. Deferred commands
recheck admission against current areas. Split preview and commit share
the depth and size limits. For a shared Nomad, call
`MoveTab`, `PlaceNode`, `FloatTab` or `FloatTabAt` on the receiving
manager. The session locates the source. Its removal policy and the
destination's placement policy must both admit the move. The transaction
pins both areas and rechecks their hosts, providers and edit guards before
publishing. Rejection restores the original slots and focus and discards
any provisional window. For a gesture, pass the source manager to `CanDock`.
Both profiles must allow dragging and the live instance resolved by the
receiver must belong to that source. Equal keys in different sessions
do not authorize a transfer.

### Session ownership and invocation

Create one [FGlobalTabManager](../../../Engine/Source/Runtime/Mona/Public/Docking/GlobalTabManager.h)
per workspace session with its unmounted root manager and root window.
Bind each local manager to a distinct Major in the root layout. The session
owns the managers. Back-references and the root window reference are weak. Local
managers can reuse the same panel identifiers and factories independently.

A child mounted before its owner uses the root window initially. After
root restore or relocation, the owning tab's area determines the child's
parent. Reparent existing floats through `MWindow::SetParentWindow` before
retiring the former parent. Closing an owner unmounts its child and
disconnects the association. Session shutdown unmounts children first.

Use `RegisterSpawner` on the declaring manager. Shared Nomad descriptors
must be present in both participating profiles. The root holds their
registry. Keep the returned token for the provider lifetime.
[FDockSpawners](../../../Engine/Source/Runtime/Mona/Public/Docking/DockSpawners.h)
caches widgets weakly and rejects recursive creation. Withdrawing a
registration invalidates its queued actions even if the key is registered
again. Recheck participating foreground providers before publishing edits.

`FindLiveTool` returns the manager holding a Nomad, including a background
tab, without changing selection. `InvokeTab` searches the same mounted areas. A fresh request at the root prefers the active eligible
child. `GetActiveChild` considers focused floats and visible owners, with
last activation as a fallback. Invocation reveals the owning Major and
selects the target, then calls `MWindow::BringToFront` on its actual window.
The window restores itself if minimized and requests native focus only
when needed. The foreground callback chooses the widget to focus.
`OpenTab` stays local. Creating a row cannot claim another manager's
live Nomad, including during layout restore.

`DockTool` opens a closed Nomad in a local primary area. Closing it records
a weak reference to the surviving stack or sibling branch only after a
successful edit. Reopening prefers the saved tab order or split side and
share while that anchor remains legal. Otherwise the requested split wraps
the local root. Use the first stack when size or depth prevents the split.
A veto ends the edit. Reset and unmount discard the remembered position.
A hidden key survives restart without holding an inactive widget tree.

### Areas and publication

[DockLayout](../../../Engine/Source/Runtime/MonaCore/Public/Docking/DockLayout.h) represents intent without widget pointers, platform handles or file access. Area zero uses the host's client size. Other areas store logical rectangles relative to a display work origin. A binary split stores the first child's share and derives the remainder. A stack holds ordered open keys and one selection. Closing a singleton panel keeps its key in the hidden list until it reopens. Closing a repeatable instance releases its key.

[Dock::FTabManager](../../../Engine/Source/Runtime/Mona/Public/Docking/TabManager.h)
owns the mounted areas for a profile. Create the manager with shared ownership.
Session members inherit their parent window and use registered factories.
Standalone managers may supply a body resolver and parent at `Mount`.
Both support a tab caption factory. The manager
creates each [MDockingArea](../../../Engine/Source/Runtime/Mona/Public/Docking/MDockingArea.h)
and binds it through a weak reference. Supply a parent window to enable floating. `OpenTab` activates an existing tab or opens it at
the requested stack. Without a target, a panel with `bStandalone` opens in
its own floating area. `ActivateTab` and `MoveTab` require a live tab.
`PlaceNode` splits the target stack on the requested side. `FloatTab`
uses the parent window's display by default. An explicit display must still
exist. Restoring a saved layout falls back to the primary display if needed.
`FloatTabAt` uses the desktop drop point. All three paths use the same
monitor-relative bounds and native window creation.
`PersistLayout` gathers a snapshot for saving. `Unmount` collects the final
state and disconnects the areas. Queued widget actions resolve their owner through the live area.
Splitting and floating can open a registered panel
directly at its destination. Moves use a surviving destination key and an
insertion side. Removing the last tab collapses empty branches.

Each accepted change restarts the manager's delayed save. `SetOnPersistLayout`
binds the storage callback. `SavePersistentLayout` cancels the delay and writes
pending changes. `Unmount` flushes the final snapshot. A failed write keeps
the live layout and reset intent available for retry.

For a global root and its main child, `RestoreWorkspace` validates both
layouts and rejects overlapping open or hidden claims before adopting
either. Bind `SetOnPersistWorkspace` to route both managers' requests to
the root timer. The callback receives both snapshots and separate reset
flags. Failure preserves both requests for retry. Other children keep
their own storage callbacks.

`FSlateApplication::DeferAfter` schedules a one-shot callback on the UI thread
using a monotonic clock. `CancelDeferred` removes a pending callback by handle.
Due callbacks run after immediate actions outside modal pumps.

Tab operations are synchronous. Input handlers use `FSlateApplication::Defer`
to leave widget dispatch before moving bodies between windows.
`ProcessDeferredEvents` drains the current batch in order outside modal pumps.
The mounted host can supply `BeginEdit` to settle an edit before detaching
live widgets. An empty guard rejects the transfer. The guard must still pass
after attachment or Mona restores the original bodies. Foreground and close
notifications follow successful publication.
`AddWindowAsNativeChild` attaches a separate native surface to the Mona
window hierarchy and inherits the parent's style source.
Platform popup ownership remains specific to popups. The host can decorate the area with menus and toolbars through
`DecorateWindow`. The area holds the hidden window weakly. The manager shows it only after
the transfer or full restore succeeds. Unbinding retires the window on
rollback, reset, redock or shutdown. Embedded areas leave their host alone.
A new split wraps the target stack. When a stack empties, its sibling replaces the parent
splitter. An empty floating area releases its window.
The [tab well](../../../Engine/Source/Runtime/Mona/Public/Docking/MTabWell.h)
retains ordered tab widgets and switches foreground independently. Mounting with
`bDocumentTabs` gives the foreground tab a persistent top marker and uses the menu
surface behind the documents. Panel tabs use a leading marker that follows stack
focus. A positive `Dock.Well.Size.y` paints a bottom rule of that height at half
opacity with a six-unit inset on both ends. Otherwise the brush fills the header.
A stack mounts only its selected body. Splitters commit both shares on release and ask
their manager to schedule a save. `GatherPersistentLayout` walks these branches and reads
the committed splitter shares, ordered tabs and foreground selections.

Cross-area moves transfer the affected bodies as one operation.
Only changed slots release their contents. A failed publication restores
those slots and leaves tab order and selection intact. Retiring an area
removes its callback targets.

Drag a tab to move it independently. Drag the unused space in a floating
tab well to move the entire area. A desktop release moves the existing
window. A single tab follows its normal placement policy, including Nomad
transfer. All tabs in a group must be eligible for the same destination
within their owning manager. A well or center drop merges the tabs in tree
order and selects the initiating stack's foreground tab. An edge drop
preserves the subtree and its splitter shares. Reject a changed source
layout or a move back into the same area. The system title bar continues
to move the window through the OS.

A tab drag keeps native capture on the source. The innermost stack uses
one hit calculation for insertion, stacking and edge splits. An active
tab splitting its own stack anchors to a surviving row. An invalid hit
stops at that stack. Only a release outside application windows can
request `FloatTabAt`, which uses the same window creation path as
`FloatTab`. Escape, capture loss or closing either surface cancels the
gesture. After dispatch, recheck the source row and registration, window
geometry, physical hit, target row and placement policy before transfer.

`FSlateApplication::SetDragPreview` borrows the non-activating,
input-transparent hint window. The drag positions a caption snapshot
in desktop units using the pointer display's work area and scale.
Renderers without native popups paint it inline. The preview owns no
live body or saved area. Clear it on every completion path. Tab input
stays in the client and publishes no native caption drag region.

`Dock::Placement` converts desktop pixels to monitor-relative logical bounds.
Window move and resize events update the area's last normal geometry and
request a deferred save. The manager queries the host display environment
once when gathering a floating layout. Minimized and maximized windows keep
their previous normal bounds. Closing a floating area returns its panels to the primary unless its only
tab is an optional standalone panel. In that case the manager closes the tab.

`RestoreFrom` checks structure and keys before pruning unavailable providers.
It repairs selection and clamps floating windows to a connected display.
Window resizing leaves the split tree intact. New splits, floating windows
and explicit splitter edits must fit their destination area.

## Layout and publication

Call `SetSurface` with logical extent and positive pixels per logical unit. Measurement runs bottom-up and arrangement runs top-down. `Hidden` reserves space without painting or receiving input. `Collapsed` also removes the allocation. Both retire subtree focus and pointer capture. `SelfHitTestInvisible` skips just the widget in picking. `HitTestInvisible` skips the whole branch. These two modes release affected capture but retain keyboard focus. Disabled visible controls still occlude widgets behind them. Visible bounds intersect the active ancestor clip and include minimum edges while excluding maximum edges. Picking searches in reverse paint order.

[Widget arrangement](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaInvalidationRoot.cpp) resolves one logical clipping policy per widget. `Bounds` is the uncut allocation in the widget's untransformed drawing coordinates. `SetRenderTransform` applies an affine transform about a normalized pivot after measurement. Singular branches retain their space and skip paint and picking. Use `LocalToSurface`, `SurfaceToLocal` and `LocalToSurfaceRect` for coordinate conversion. DPI converts surface units to device pixels at the boundary.

`Clip` is the surface-space bounding rectangle used for broad-phase picking and popup placement. Use `Geometry.Contains` for pointer tests. It checks the inverse transform and all inherited clipping zones. `PaintClip` bounds the inherited paint zone. Paint callbacks work in drawing coordinates. Publication maps their elements into surface space. Axis-aligned clips use scissors and oblique zones clip quad geometry before submission.

- `GetClipping()` defaults to `Inherit`. Siblings can share the same scissor. An offscreen inheriting container can still arrange visible children outside its bounds. Only visible entries participate in hit testing and normal paint.
- `ClipToBounds` intersects the zone with the allocation. Scroll and table viewports, headers, editable text, splitters, dock stacks and live viewports establish boundaries. Popup roots start their own bounded subtree. An intentional popup shadow can still use a separate paint mask.
- `OnDemand` adds the intersection when either measured dimension exceeds the allocation. Text, constrained panels and control content use this to prevent overflow. Changes affecting this decision require arrangement. The surface remains the outer limit. Pixel rounding remains in batching and binding.

### Construction and slots

[MWidgetSwitcher](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidgetSwitcher.h)
retains its declarative `Slots` and mounts one page at a time. Pass the initial
`WidgetIndex` or call `SetActiveWidgetIndex`. Leaving a page detaches its
subtree, releasing focus, capture and active timers while retaining widget
state. Restart page-specific timers on activation when needed.

[Widget construction](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) uses `MNew<T>` or `MAssignNew(Out, ...)`. The widget defines `FArguments` for named values, attributes, events and content. Give every declarative widget a public default constructor and `auto Construct(FArguments Args) -> void`. For example, `MNew<MScrollBox>({.RevealPadding = 6})` supplies a float at the call site. Use typed fields for layout values so integer literals can be checked before template forwarding. Keep precision-changing conversions explicit at the boundary with model data. Put layout settings such as item dimensions and splitter orientation in the same nested `FArguments` type. `MNew` allocates with `std::make_shared` and calls `Construct` once under shared ownership. Export out-of-line virtual overrides when consumers allocate a widget across a module boundary. Use named arguments for records with optional callbacks, such as `MObjectReference::FArguments`. Initialize fields needed by virtual style callbacks before calling a base `Construct`. Do not call `Construct` again to update a live widget. `MNew` returns an initialized widget and `MAssignNew` assigns it after initialization. Enforce construction preconditions with `require`. Handle recoverable failures such as unavailable menu data before creating the widget. For example, a button accepts either a caption or default content. The [responsive toolbar](../../../Engine/Source/Runtime/Mona/Public/Widgets/MResponsiveToolbar.h) requires distinct leading, middle and trailing content.

```cpp
std::shared_ptr<MButton> Apply;
auto Row = MNew<MHorizontalBox>({.Slots = {
    {.Content = MAssignNew(Apply, {.Caption = "Apply", .OnClick = OnApply})},
    {.Content = Preview, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {.Left = 8}}}
}});
```

[Containers](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaChildren.cpp) own an ordered sequence of stable slots. A child weakly references its incoming slot. Leaves expose an empty child view, compounds replace a single content slot and panels manage multiple slots. Treat child views as borrowed. Copy the elements when a callback may mutate the list. Validate a full batch before attaching any child. Reject windows, existing owners, cycles, duplicate content and invalid layout. Reorder an exact permutation with `SetChildOrder` to preserve focus, capture and slot identity.

Derive from `TMonaPanel<Placement>` for public edits or `TMonaSlotPanel<Placement>` for a controlled API like the [pass diagram](../../../Engine/Source/Editor/LevelEditor/Private/Panels/MRenderingDiagnostics.cpp). `SlotAt` exposes the content, typed value and common layout. Start, Center, End and Fill apply inside padding. An optional `IsValid()` on placement rejects invalid values. Placement changes request measurement by default. A placement type can supply `NeedsMeasure(Next)` to narrow invalidation to arrangement. Include [MTableRowBase](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTableRowBase.h) for custom rows and [MTableViewBase](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTableViewBase.h) for a scrollable table body.

Use the same `FSlotArguments` for construction, `AddSlot` and `SetSlot`. Specify `Content`, panel-specific `Placement` and common `Layout` by name. For example, `Row->AddSlot({.Content = Footer, .Placement = FMonaBoxSize::Fill()})` adds a stretch slot. A slot's optional `Binding` supplies `TAttribute<FSlotSettings>` with both placement and layout. The panel samples it with widget attributes. A literal edit removes the previous getter. `SetSlot` edits the live slot directly. It returns false for a missing child or different parent. A sample with invalid settings leaves the previous geometry intact. Deferred edits to a retired slot cannot affect a later attachment of the same child. Keep binding captures weak when referencing an owner.

### Layout controls

[MSizeBox](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaLayout.cpp) measures one child. Pass `Width` and `Height` at construction or change them through `SetConstraints`. `FMonaOptionalSize` reserves `-1` for an unspecified dimension, limit or padding override. Other negative values and nonfinite sizes are invalid. Splitter shares use the same sentinel to reserve the desired length. An explicit override, including zero, takes precedence over limits. Otherwise the padded desire is clamped to optional minimum and maximum. Missing or collapsed content measures zero. The parent still controls the actual allotment. Use a non-Fill parent alignment to honor a smaller desired extent.

[MClippingHorizontalBox](../../../Engine/Source/Runtime/Mona/Public/Widgets/MClippingHorizontalBox.h) arranges whole auto-sized commands in priority order. Add the overflow menu last. Set `StretchLastCommand` to let the final command use spare width when all commands fit. The overflow menu must provide access to all commands that can be omitted. When space runs out the panel reserves the menu width and hides trailing slots. After layout it disables only their wrappers, preserving the measured width and command enablement for menu queries. When the visible slots change, the panel dismisses any open overflow menu so its next opening reflects the new layout. Focus follows the last visible enabled control when its previous slot disappears. Scrollable content keeps its own navigation rules.

[MResponsiveRow](../../../Engine/Source/Runtime/Mona/Public/Widgets/MResponsiveRow.h)
keeps a field mounted and shows the first measured action group that leaves
the field its requested minimum width. If none fit, the last group moves
below the field. Without a field the row hides when no group fits. Provide
a separate menu for those shortcuts. Inactive choices stay measurable but
leave keyboard navigation. Each group can nominate a focus target for
resizes. The row can also return focus to the separate menu.

MHorizontalBox and MVerticalBox measure the sum of constrained child sizes on their main axis and the cross-axis maximum, including visible padding. During arrangement Auto reserves its clamped desire. `FMonaBoxSize::Fill(Weight)` requests a weighted share of remaining space with a zero basis. Each share is clamped independently. StretchContent starts from the clamped desired size and distributes the residual by grow weight or by shrink weight times basis. Redistribute remaining space among items that can still grow or shrink. Unused space stays at the end. Hard minimums and oversized Auto slots can overflow and are clipped by ancestors.

MOverlay uses signed Z order and stable insertion order for ties. Higher layers paint later and pick first. Changing Z preserves the logical Tab sequence and the separate root popup. MGridPanel takes a zero-based FMonaGridCell. Positive spans must end within 4096 tracks per axis. Each track takes the maximum of the padded contributions divided by span. SetColumnFill and SetRowFill distribute remaining space by weight. Zero restores Auto. Empty gaps inside the occupied range may take fill. Spanning cells use shared prefix edges.

Use `MSplitterHandle` for a single boundary in a custom layout. The owner supplies the available extent, limits, visible size and stored preference. The handle measures pointer movement from the visible size, previews a fraction of the extent and commits on release. Escape, capture loss and changes to the available extent cancel the drag and restore the preference. Override `ResetShare` to handle a double-click. Details uses this for the component tree and shares drag handling with the property columns.

[MSplitter](../../../Engine/Source/Runtime/Mona/Public/Widgets/MSplitter.h) creates a fixed sequence of panes and retained handles. A missing share reserves the pane's desired length subject to its minimum. Fractional panes divide the remaining space after visible handle thicknesses. When minima fit, a short pane borrows from earlier fractional panes first, then later ones. Otherwise the splitter keeps proportional lengths and disables dragging. Collapsed panes keep their original indices and consume no space.

Only two adjacent visible fractional panes can resize together. Splitter.HitWidth centers the hit region on the painted strip. The handle captures the pointer and previews from the press geometry. GetShare returns committed values. On release a bound `FOnResizeRequested` receives both indices and proposed shares. The owner applies accepted shares with `SetShare`. Unbound splitters commit on release. Loss of capture or a change to the visible tracks, bounds, scale or handle metrics discards the preview. Palette changes preserve capture.

### Active timers and wake scheduling

Use `RegisterActiveTimer(Period, Callback)` on a mounted widget for work that ends. The callback receives monotonic seconds and elapsed seconds since registration or the previous invocation. Return `EMonaActiveTimerReturn::Stop` or `Continue`. Store the weak handle to cancel early. An invalid period or a detached owner returns an inactive handle. Dropping the handle does not cancel the callback. Avoid strong captures of the widget. The root retires timers on detachment, even if the same widget immediately returns. Use `ScheduleOnce` on the root for a widget-bound absolute deadline.

A positive period starts after one interval. A late callback fires once, then resumes at the next boundary of the original period. Zero means once per eligible `Update`. Timers added during a callback wait for another pass. A callback can cancel itself or a sibling. Dispatch, tick, layout and nested updates cannot recursively advance timers. Hidden windows and hidden or collapsed branches suspend callbacks. On return an overdue timer runs once. A blocked owner waits while the active modal window continues. Supply a monotonic seconds function to the root constructor for deterministic tests.

The [update driver](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaUpdateDriver.cpp) runs attribute updates before ordinary timer delivery. The [application](../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) merges window deadlines and can shorten an existing platform wait. A timed wake between engine frames runs due callbacks without ticking widgets, advancing simulation or publishing a frame. Continuous and zero-period work respects host pacing. Input, geometry changes and completed work posted through `RequestWidgetUpdate` request a surface update. Marshal worker results to the application thread before requesting an update. Bound getters require frame service while eligible for evaluation. A cached viewport image continues requesting the current scene output even when the surface reuses its paint snapshot.

An update services queued edits, attributes and timers, then resolves layout and pending pointer movement before publication. Layout can measure newly mounted rows and correct their visible range. When that correction changes the tree, the root computes geometry for the corrected tree and schedules further dynamic work. A physical input arriving before the next update services pending viewport correction before selecting a target. A table that superseded its own mapping waits for its widget update. It retains the previous snapshot if the geometry is still invalid. An idle surface with no new work reuses its snapshot. Paint callbacks cannot drain the input queue as part of publication.

Several wake reasons can coincide. A viewport alone needs submission but can reuse the UI snapshot.

The caret uses a half-second active timer. Input restarts the visible phase, selection dragging holds it visible and focus loss cancels it. A drag session owns a zero-period timer on the current destination surface so releasing the source row cannot stop edge scrolling.

Native surface preparation calls `FMonaWidgetRoot::TickWidgets` before layout and paint. A widget opts in by overriding `CanTick` with a constant result and implementing `Tick`. The callback receives the previous arrangement (empty before first layout), monotonic time and the elapsed seconds since the previous tick pass. It may edit the tree. The root skips detached, hidden and collapsed branches. Clipping alone does not suppress updates. Layout, input and repeated `Update` calls never advance widget ticks. Headless hosts call `TickWidgets` explicitly when advancing a frame.

For discrete changes, `RequestWidgetUpdate` coalesces requests on the mounted root.
The root invokes `OnWidgetUpdate` once before evaluating attributes, including
for collapsed widgets that need to become visible. Requests made during that
pass wait for the next update. `OnRootChanged` lets a widget schedule its initial
update on attachment and release resources on detachment.

### Inspecting a surface

The [root](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetRoot.h) coordinates attachment, input and surface geometry. Its [driver](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaUpdateDriver.cpp) samples mounted widgets. [Arrangement](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaArrangement.cpp) indexes the same proxies used by the [publisher](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaPaintPublisher.cpp). The [router](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaEventRouter.cpp) takes a temporary strong path during delivery. Stored paths and scheduled widget work expire on detach, even if the same object immediately returns to the same surface.

In non-Shipping builds, call `Inspect(Pixels)` on the application thread outside dispatch and traversal. Like `Pick`, it can resolve pending layout. The leaf-first path includes disabled hits, ancestor geometry, focus, capture, type and optional name. The returned values do not keep widgets alive.

### Bound attributes

[Declarative arguments](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaDeclarativeSyntax.h) live in a widget's `FArguments`. Use `MONA_ARGUMENT` for construction data, `MONA_EVENT` for a callback, and `MONA_ATTRIBUTE` for a value or getter. The generated `Name_Lambda` setter accepts a getter directly. Use `Name_Weak` or `TAttribute<T>::CreateWeak` to read through a weak owner. The reader receives a reference while the owner is alive. After expiration it returns the fallback, which defaults to a value-initialized T. [MFilterButton](../../../Engine/Source/Runtime/Mona/Public/Widgets/MFilterButton.h) binds selection, compact presentation and reset availability independently.

### Registered attributes

[TAttribute](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaAttribute.h) carries a constant or a sampled getter. Declare the cache and invalidation reason together, for example `TMonaAttribute<std::string, EMonaInvalidateWidgetReason::Layout> Caption`. The member address identifies the binding on each instance. Include the base descriptor and register inputs before the attributes that read them. Visibility bindings run first, then ordinary bindings. Each phase follows registration order.

```cpp
auto GetAttributeDescriptor() const -> const FMonaAttributeDescriptor& override
{
    using F = FMonaAttributeDescriptor;
    static const F Descriptor(MSizeBox::GetAttributeDescriptor(), {
        F::Member<&MPreview::Model>(),
        F::Member<&MPreview::Caption>()
    });
    return Descriptor;
}
```

Call `Caption.Assign(*this, Source)` for either kind of getter or a literal. Assigning a literal unregisters the old getter even when the value compares equal. A control can commit a local change with `SetLocal` and retain the binding. Keep draft input outside the committed cache. A comparison policy on the member decides equality. On change, the widget stores the value, invalidates the declared reason and runs the registered callback. Use `None` if a callback updates children through their setters. See [text](../../../Engine/Source/Runtime/Mona/Private/Widgets/MLabel.cpp) and the [Outliner row](../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp). A registered change callback takes precedence over a per-assignment callback. For numeric drafts and brushes, the custom setter compares the model input and chooses invalidation based on the edit state or size change.

`FMonaWidgetRoot::Update` evaluates parents before children. A collapsed widget can restore itself. Other bindings and descendants wait until the branch is visible. Use a single snapshot for controls that must agree. Widget and slot getters only read model state. Keep binding changes, slot edits and widget tree mutations out of getters. Use change callbacks to update dependent controls or remove children after a value changes.

Use `TAttribute<T>::CreateLambda` for values read from a model. `Transform` maps a constant once and adapts a getter for each sample, as in [toolbar slot padding](../../../Engine/Source/Runtime/Mona/Public/Widgets/MIconButton.h). Avoid owning a widget from its binding.

Use change-aware setters outside traversal. Desired-size inputs, tree edits, collapse and pixel scale changes invalidate measurement, arrangement and paint. A logical resize at unchanged scale, alignment or box weight changes require arrangement and paint only. Color changes invalidate paint alone. `Pick` and input dispatch refresh stale geometry without publishing paint. `Update` returns the same immutable snapshot while clean. `GetSnapshot` only reads the last publication. Snapshot reuse says nothing about GPU uploads or presentation.

[Invalidation](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaInvalidationRoot.h) keeps picking, layout and paint consistent with the current tree. A partial update must produce the same visible result as a full rebuild. Use `RequestFullRebuild()` to compare them. Treat paint counts, fallback counts and traversal order as diagnostics.

Use `MeasureLeaf` when a leaf's content can affect its desired size. A size change must reach its ancestors and dependent siblings before the next pick or publication. Recompute ancestors until the desired size stabilizes. Repair the affected arrangement and moved hit entries while proxy membership stays stable. Changes to membership require whole arrangement. Structural edits, visibility, DPI changes and missing layout proxies can require full measurement. Clipped content still contributes to measurement. A collapsed branch contributes nothing until shown, then reflects its latest state. Removing a widget retires its pending work, including when another widget takes its place.

Use `PaintSelf` for local visual changes such as hover or capture. Use `Paint` when descendants inherit the change. For recurring changes, use an [active timer](#active-timers-and-wake-scheduling) and invalidate when the visual changes.

Scrolling must update hit targets and clips together. A scroll, refresh or resize can change which rows are visible. Static siblings retain their appearance.

Tree edits are synchronous. Keep the mounted tree stable during attribute reads, measure, arrange, paint and ownership notifications. Use `RequestWidgetUpdate()` to make structural changes in `OnWidgetUpdate()`. Explicit invalidations raised by traversal callbacks wait for the next layout refresh so a widget can request another measurement without reentering its current pass. Input-only layout can consume measurement while leaving paint pending.

Mounted containers with dynamic children update their child set after arrangement, outside tree traversal. The root repeats layout when those edits invalidate geometry. A fully clipped or collapsed container receives an empty clip even when an ancestor skips its arrangement.

### Table viewport and pinned header

[MTableViewBase](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MTableViewBase.cpp) owns a vertical viewport in MonaCore. A derived view supplies the line count and implements `RegenerateItems(begin, end, reset)` for the half-open range intersecting the current clip. A clipped view receives an empty range. The view decides how lines map to items, which widgets survive and how to resolve a pending scroll target. Keep the published line count nonnegative. `RequestListRefresh()` invalidates outstanding navigation requests and coalesces refreshes until layout. `IsPendingRefresh()` indicates an unpublished change.

The body owns the offset in logical units. `GetScrollMetrics()` reports the offset, viewport height and full content height, including unrealized lines. `Position()` maps the available travel to 0–1 and `ThumbFraction()` reports the visible proportion. `SetScrollOffset` and `ScrollBy` return whether the offset moved. Wheel input can bubble at either limit. Focus reveal, drag scrolling and manual scrolling share the same bounds. `SetOnScrolled` reports changed offsets after row regeneration, coalescing intermediate moves. The callback can publish another snapshot.

In Mona, mount [`MNew<MTableView>({.Body = List, .Header = Header})`](../../../Engine/Source/Runtime/Mona/Public/Widgets/MTableView.h) in a vertically constrained slot. Pass detached widgets. The optional header stays above the scrolling body, with the same available width as the rows. `EMonaTableScrollBar::Auto` reserves a strip only when content overflows. `Always` keeps that width reserved and `Hidden` leaves scrolling available without the bar. Configure thickness, minimum thumb length and brushes through the `TableScrollBar` style. A track click pages by the body height. Thumb dragging preserves list focus and selection. Hiding the bar or changing its travel during a drag releases capture. A bare `MListView<T>` remains usable without a frame.

### Virtual list identity and data sources

[MListView](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MListView.cpp) realizes rows in the clipped viewport. Rows have a fixed height by default. The model owns item values, sorting and filtering. Choose the item type when constructing the view.

- Pass a borrowed vector to `MListView<T>` or `MTileView<T>` with `.ListItemsSource = &Items`. Keep the vector alive until replacement or detachment. A `TMonaItemsSource<T>` callback can also supply a `TConstArrayView<T>` valid through the read. A flat view reads the current order directly. Call `RequestListRefresh()` after edits and discard iterators before changing the source. Replacing the source retires its bindings. Reassigning the same plain vector pointer does nothing.
- Supply an optional lookup to `TMonaItemsSource<T>` when the model can find a position efficiently. It receives the current array view and the item and returns an optional index. Without a lookup, a position query searches the array. Multi-selection repair intersects membership with a plain array in one pass. Selecting all still visits the source.
- Items must be copyable and unique under `TMonaListTypeTraits<T>::Hash` and `Equal`. Selection, scrolling, clicks, `WidgetFromItem` and `ItemFromWidget` use the item itself. An empty selection uses a null pointer for raw and shared pointers, or an empty optional for values. Supply valid, non-null items in a flat source. Integer zero is a value.
- Use [MIndexListView](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MIndexListView.h) for positional output without item storage or selection. It shares row layout and recycling with typed lists through [MListViewBase](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MListViewBase.h). Call `SetItemCount` to reset positional bindings even when the count stays the same.
- Use the original shared node as the item for an object hierarchy. The typed view owns selection, scroll targets and mounted items. A row holds a weak owner and its current position. Use the typed item supplied at generation for domain actions. The tree indexes its own projection. Positions are valid only for the current order.
- Supply roots through `.TreeItemsSource = &Roots` and append direct children in `OnGetChildren(Item, Out)` for `MTreeView<T>`. The tree owns its visible order. The `TConstArrayView<T>` returned by `GetItems()` borrows the flat source or the published tree order. Discard it before editing the source or publishing a new order.

`OnGenerateRow(Item, OwnerTable)` receives the typed item and a shared pointer to the owning `MTableViewBase`. Return a non-null, detached `MTableRowBase` or derived row. Keep the source stable during generation and release. Capture the owner weakly in long-lived callbacks. The view retains each surviving visible item's widget and releases rows that leave the viewport. The list removes the item mapping before `ResetRow`. Use the detached row passed to `OnRowReleased` for cleanup.

[MTileView](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTileView.h)
takes a minimum width and fixed line height, for example
`MNew<MTileView<std::string>>({.ItemWidth = 96, .ItemHeight = 120, .ListItemsSource = &Names, .OnGenerateTile = Generate})`.
Padding is inside each cell. The generator and `OnTileReleased` work on
individual items. Horizontal navigation moves by item and vertical navigation
moves by line. Use `GetNumItemsPerLine()` for line-based prefetch. A resize
keeps a visible selector in view or anchors on the first visible item.
`CaptureScrollAnchor` and `RestoreScrollAnchor` work with all three views.
They retain item identity and displacement within its line.

For wrapping content, call `EnableMeasuredRows()` on a keyed list with a
source. The constructor height is the minimum and the estimate for unmeasured
items. Layout stores cumulative excess height only for realized lines that
exceed the estimate. A source refresh drops the old measurements and measures
the new viewport. Use `GetLineAtOffset` and `GetLineOffset` for scroll anchors. The
end of the content maps to the item count. Offscreen heights are estimates
until the corresponding rows return to the viewport. Widgets attached during
dynamic layout evaluate their bound attributes before first measurement.
Existing controls keep their regular evaluation schedule.

Forms can call `SetTabThroughRows(true)` to let Tab and Shift+Tab reveal
additional rows after exhausting mounted focus targets. Navigation continues
past disabled and nonfocusable rows in either direction and resumes in the
enclosing scope at the list boundary. The default visits only mounted controls.

Keep item equality stable across sorting and filtering. Use `IndexOfItem` for the current position. A surviving focused item stays at its previous screen position within scroll limits. Preserve focus, drafts and capture for surviving visible items. Removing an item, hiding the list or scrolling a row out cancels ownership before release. Returning an item later does not restore a cancelled interaction.

Update a retained row directly for a value-only change. `RequestListRefresh()` coalesces updates until layout. After selection repair, the generator compares the clipped window to mounted identities. An unchanged reusable window skips binding. A changed window reuses overlapping identities, updates moved indices and initializes only new rows. Capture survives a refresh if the binding, selection and press geometry remain valid. Use `RebuildList()` to discard all bindings on the next layout, including when switching to a different model that reuses equal items.

`GetVisibleRow(index)`, `WidgetFromItem(item)` and `ItemFromWidget(row)` describe mounted direct rows. Use `GetNumRealizedRows()` and `GetRealizedRowAt(position)` to update visible presentation in display order. Position zero denotes the first mounted row, even after scrolling. `GetVisibleRow(index)` takes a source index. A pending refresh revokes the mapping and reports zero rows. Requery positions after layout or a source change. A released row no longer identifies a mounted item. `RequestScrollIntoView(item)` schedules local scrolling on the next visible layout without assigning focus. It follows the latest order and takes precedence over focus anchoring. Removal, a rebuild or a subsequent manual offset change cancels it. A clipped ancestor may still limit visibility.

### Virtual list selection

Stable lists own a [selection model](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MListSelection.h) per view. Selection defaults to `None`. Enable `Single`, `SingleToggle` or `Multi` with `SetSelectionMode` or at construction. Moving from multi to single preserves a sole selected item and clears ambiguous selections. Disabling selection clears the selector, range anchor and membership and releases the list's own focus.

Read `IsItemSelected(Item)` when painting a row. The selector identifies the keyboard position and can point at a deselected item. Keyboard focus belongs to the list or a descendant independently. A selection change invalidates paint without rebinding rows. `GetSelectedItems()` enumerates the selection set, including unrealized items, with no ordering guarantee. Use the selector for keyboard position and the domain model for primary selection. Publication prunes removed items, selector and anchor. Reordering and rebuilding preserve surviving items.

- Use `SetSelection(item)` to replace membership and `SetItemSelection(item, selected)` to add or remove a member. In multi mode these Direct operations preserve the selector and range anchor. User input updates both, including Ctrl deselection. Shift keeps the starting anchor and moves the selector.
- Selection commands return whether membership changed. `SetOnSelectionChanged` receives a representative nullable item and `EMonaSelectInfo`. A user gesture can confirm unchanged visible membership. Read the full set from the list before changing a source or calling another handler.
- Child controls have first refusal. A plain row selects on press. Table rows update local selection on press and notify on release or before drag creation. A plain press within a selected group preserves it until release over the row. Drag detection cancels that collapse. Ctrl toggles and Shift adds the visible range.
- With list focus, Up, Down, Home and End move the selector and request scrolling before notification. Multi-select Ctrl navigation adds an item, Shift replaces the range and Ctrl+Shift extends it. Ctrl+A selects all. Accept selects the current item, toggling in single-toggle mode. Ctrl+Space toggles in multi mode by default. Call `SetControlSpaceSelectionEnabled(false)` on a list or tree to let the enclosing command scope handle that chord. Tab and focus transfer alone leave membership unchanged.

### Owner-controlled selection

Keep persistent keys in the domain. In the active view's selection callback ignore `Direct` and map the selected items to keys for pointer, keyboard and navigation changes. A filter or collapse can remove visible members without changing the domain. After publication call `SetSelection(span)` with the primary item first. The list skips missing and excluded items and publishes at most one Direct membership change. A repeated restore preserves a deselected keyboard cursor.

Use `SetItemHighlighted` for independent highlights such as the Outliner folder. Use `SetOnItemClicked` to handle a completed click on such a row. The row can participate in drag detection while remaining outside membership and ranges.

[MTreeRow](../../../Engine/Source/Runtime/Mona/Public/Widgets/MTreeRow.h) provides styled rows for sorted hierarchies. Create each row with `MNew<MTreeRow>` and call `SetItem` on each binding. Rows share the expander, icon, ellipsized name, optional caption and whole-row parent drop target. Narrow rows prioritize the name over optional icons and captions. A leading control can consume input independently. The context callback receives the row and the pointer position. Use `FMenuBuilder` and `PushMenu` for row actions. The stack owns arrow navigation, scrolling, dismissal and focus return. Hosts revalidate domain targets before editing.

### Tree views

[Details](../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsTree.cpp) uses `MTreeView<std::shared_ptr<FDetailTreeNode>>`. The tree reads children to decide which rows have expanders and preserves paths to expanded descendants when an ancestor closes. Keep child queries synchronous and read-only. Use `RequestTreeRefresh()` after changing the hierarchy.

Supply `OnGetParent` to reveal arbitrary hidden descendants. Supply `IsSelectable` to exclude headings or folders from selection. Visible rows store parent positions in preorder. Sparse entries track whether a branch is open or has open descendants. Closed branches without open descendants drop out of this map. A projection visits visible nodes and those paths, including the cost of enumerating their direct children. Virtualization limits widget work to mounted rows.

The [Outliner](../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerHierarchy.cpp) keeps shared nodes across reorders and looks them up by object key or folder GUID. It restores only saved open keys, including default-open folders. Search collects its temporary expansion keys while marking matching paths. The [component tree](../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) restores persistent state by component key across header rebuilds. The [Content Browser](../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowser.cpp) keeps physical and favorite nodes distinct.

Each `MTreeView` starts collapsed and owns its expansion state. `GetTreeItemsSource` returns the root source. `GetRootItems` and `GetChildrenForItem` query the active hierarchy. The shared list base handles scrolling, selection and virtual rows. Only the tree publishes the expanded preorder.

Call `CaptureScrollAnchor` before replacing a tree to remember the first visible item and logical scroll offset. Call `RestoreScrollAnchor` after restoring expansion, before requesting any explicit selection reveal. For deferred publication use `SetOnItemsProjected`, as the Outliner does. With a fixed line height, a surviving item retains its partial row offset. When the item disappears, the old offset is clamped to the new scroll range.

Use `SetTreeItemsSource` to queue a replacement. Call `SetExpandedItems` after assignment to restore a whole set of expanded items together. `RequestTreeRefresh()` schedules projection of the current source. Check `IsTreeRefreshPending` before translating user input into model commands. Tree drag proposals cannot commit against a pending refresh.

For a move under a previously closed ancestor, supply the saved open items and `OnGetParent` so the tree can mark the new path. Pass an explicit list of expanded items to restore the complete state in one projection without issuing user expansion callbacks. An empty list collapses everything. Projection prunes unreachable items and leaves. Changes to depth and branch status update indentation and expanders even when the visible order stays the same. Payload changes on retained rows require the model owner to update the row content.

Expansion updates `IsItemExpanded` immediately and calls `SetOnExpansionChanged` before the next projection. Multiple changes before the table update share one projection. Request reveals before this update so their ancestor changes join the same pass. Use `SetOnItemsProjected` to restore selection against the new order. An explicit reveal takes priority over an old scroll anchor.

- `SetItemExpansion` changes one branch or its entire subtree with the recursive flag. Ordinary collapse preserves descendant expansion. `ClearExpandedItems` resets all branches. `SetOnExpansionChanged` reports changed branches.
- Selection and ranges follow the visible order. Publication after collapse prunes hidden membership, selector and anchor. `RequestRevealItem` expands ancestors and requests scrolling without selecting the target. Use `RequestScrollIntoView` for an already visible item.
- With selection enabled and the tree focused, Right expands or moves to the first selectable child. Left collapses or moves to a selectable ancestor. Shift+Right and Shift+Left expand and collapse a branch recursively. Up, Down, Home and End use list navigation.
- Place [MTreeExpander](../../../Engine/Source/Runtime/Mona/Public/Widgets/MTreeExpander.h) in an auto-width slot before a row label or inside the tree column of a multi-column row. It reads the bound item after layout, reserves indentation and arrow space even for leaves, and consumes arrow presses without selecting the row. Shift-click changes the entire subtree. Arrow presses, keyboard expansion and accepted drag hover use `ExpandFromInput`. The optional input predicate on `SetOnExpansionChanged` can disallow changes during search while programmatic restoration stays available.

### Tree drag and reparenting

Use `MTreeView::SetDragDrop(Begin, Receive, HoverSeconds)` to register a source, a receiver or both. Typed views call `Begin(Item)` and `Receive(Event, Item, Zone, Phase)`. `Begin` returns a fresh operation or null. The operation retains its concrete type across windows. The source guard checks the originating view, tree publication and registration revision. Targets outside a tree must check `IsSourceCurrent()` and any domain-specific validity before acting.

Keep `Validate` free of model edits. It runs on hover and again at release. The target row measures time in the same zone and resets on leave. Only an accepted release invokes `Drop`. The destination commits the command and requests a fresh projection through its usual model change path.

The optional [decorated operation](../../../Engine/Source/Runtime/Mona/Public/Application/MonaDecoratedDragDropOp.h) draws a clipped label at the current surface scale. Call `SetToolTip` during accepted drag-over to replace the default label for that sample. A rejecting target can call `SetRejection` and keep bubbling. The first rejection applies only if no ancestor accepts the gesture. Motion without feedback restores the default.

Selectable rows and rows with an item click handler can capture the pointer and detect a drag. Pending refreshes, source replacement and changes of drag policy prevent stale commits. The tree keeps the gesture across row release and hover expansion. Replacing either drag registration supersedes the other.

The destination owns hierarchy changes. Validate the business target again on release and perform the edit through the domain command, including undo and cycle checks. Request a refresh after a successful change.

- Continuous accepted hover over the center of a collapsed branch expands it after 0.5 seconds by default. The timer uses the same capped frame deltas as edge scrolling. Changing target or zone, losing acceptance or leaving the tree resets the timer. Scrolling takes priority. Cancellation leaves already expanded branches open and discards the pending move.

### Table rows

Use [MTableRowBase](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MTableRow.cpp) for custom painting or [MTableRow](../../../Engine/Source/Runtime/Mona/Public/Widgets/MTableRow.h) for the shared table row style. Both take one child through `SetContent`. For a plain control, return `MNew<MTableRowBase>({.Content = Control})`.

- Override `InitializeRow` to read the published owner, item and index. Sorting a surviving row updates the index without initializing it again. A pending refresh temporarily revokes lookups. When the list releases a bound row, `ResetRow` runs after detachment and before `OnRowReleased`. Clear per-item subscriptions there. The owner reference is weak.
- Resolve the current binding by item. The table keeps no spare rows. `RebuildList()` releases the mounted rows and generates the visible range again.
- `MTreeRow::SetLabelEnabled` accepts a literal or a binding. It controls the name and caption together, leaving selection and leading controls independent.
- Use `IsItemSelected`, `IsItemSelectable` and `HasSelectorFocus` for presentation. The `TableRow` style provides even and odd backgrounds, hover, active and inactive selection, and a separate selector marker. Selection is active while the list contains focus. The marker requires list focus and can remain visible on a deselected item. Row brushes paint before content.
- Use the tree `IsSelectable` callback for rows that remain visible outside selection ranges.
- A child that handles the press keeps its own gesture. Otherwise a selectable table row captures the pointer and requests list focus. Pressing an already selected single-toggle item or pressing within a multi-selection without modifiers defers deselection or collapse until release over that row. Moving five logical units triggers `OnDragDetected` once and cancels the deferred action. Capture loss, rebinding, source replacement and intervening selection changes also cancel it. Return a drag operation from `CreateDragOperation` to transfer the gesture to the root. Returning null keeps row capture through release.

### Header and multi-column rows

Use [MHeaderRow and MMultiColumnTableRow](../../../Engine/Source/Runtime/Mona/Public/Widgets/MHeaderRow.h) with a keyed list. Default-constructed multi-column rows resolve the pinned header from their enclosing `MTableView`. For a custom layout, pass the header explicitly to the row and arrange the header and body with equal available width on the same surface. Rows consume the current column snapshot during layout.

- `MNew<MHeaderRow>` and `SetColumns` require unique, nonempty `FName` IDs and valid widths and cell padding. The vector determines display order. Invalid replacements leave the old snapshot intact. Use `SetColumnVisible` to toggle a column and `SetColumnWidth` to change a width or weight.
- Fixed and manual columns reserve logical units. Fill columns share the remaining width by positive weight. `MinWidth` reserves a minimum for Fill and sets a lower bound on fixed and manual widths. The header and rows share horizontal layout rules. Header labels follow the cell's horizontal alignment and padding.
- Manual columns have a six-unit grip and a minimum width of at least six units. Columns following the last visible Fill resize from the left edge. Other manual columns resize from the right. The idle divider is one unit wide. Dragging respects the space reserved by other visible columns. Capture loss rolls back the preview unless an external change superseded it.
- Derive a row and implement `GenerateWidgetForColumn(columnId)`. Read the item bound during row generation. Return a detached widget or null for an empty slot. Read a mounted cell with `GetWidgetForColumn`. Resizing and reordering preserve surviving cell widgets and focus. Hiding or removing a column releases its cells. Showing it generates new ones. Releasing a row clears its cells. Value-only changes can update an existing cell directly.
- Give a sortable column an `InitialSort` direction and pass an `OnSort` callback to the header. A click or keyboard activation requests that initial direction or the opposite of the current direction. The model decides whether to accept. On acceptance, refresh the order with `RequestListRefresh` and the single sort indicator with `SetSort`. Sorting uses item equality and preserves selection. A callback that references the owning view should capture it weakly.

### Table row drop zones

Implement `OnCanAcceptDrop` and `OnAcceptDrop` on a [table row](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MTableRow.cpp). The first callback receives the drag event, proposed `EMonaItemDropZone` and current bound item. Inspect the typed payload and return the proposed zone, a replacement zone or `std::nullopt` to reject. Keep this query free of model edits. Drop eligibility is independent of selection. Rejected drags can bubble to an ancestor.

For a vertical row, the top and bottom bands each use one quarter of the full arranged height, clamped to 3–10 logical units. The upper band proposes `AboveItem`, the lower band proposes `BelowItem` and the middle including the boundaries proposes `OntoItem`. Clipping restricts the hit without moving the boundaries. On release the row repeats the query with the current binding and position. Only `OnAcceptDrop` commits the model edit. Return true if the edit succeeded. Refresh the edited list or tree after the command.

`GetItemDropZone()` reports feedback only for the active handler. The `TableRow` style supplies `DropAbove` and `DropBelow` insertion brushes with thickness from their logical height, and a full-row `DropOnto` brush. The root paints feedback above content and below the pointer preview. Custom rows can override `OnPaintDragOver`.

An accepting row scrolls its list while the pointer stays near the visible top or bottom. Each edge band spans one quarter of the clipped viewport up to 24 logical units. Speed increases linearly to ten rows per second. `Update()` uses elapsed monotonic time during a drag. Hosts and tests can supply seconds with `Update(deltaSeconds)`. The root caps a step at 100 ms and rechecks the hit and feedback after layout and row release, including frames without pointer motion.

### Brushes and static images

An icon brush retains one immutable resource with a label, logical extent and four scale variants. A missing, truncated or mismatched revision preserves the extent and accessible label and supplies no pixels. Paint resolves the variant for the current surface and retains its image through submission. Tint changes reuse the same image. An editor catalog can own these resources without introducing an editor dependency in Mona.

[FMonaBrush](../../../Engine/Source/Runtime/Mona/Public/Styling/MonaBrush.h) describes no drawing, a solid fill, a stretched image or a sliced box. `MImage` accepts a literal or bound brush at construction or through `SetBrush`. The selected region supplies its logical size. A literal replaces a binding even when both yield the same brush. A styled image can derive from `MImage` and call `SetBrush` when its named style changes. Replacing the pixels or tint at the same size only repaints. Frame brushes use their allotted bounds. Slot padding controls content placement independently of slice margins.

Pass `FMonaImageData::Create` a `TConstArrayView64<uint8>` of tightly packed top-down RGBA8 UNORM rows and straight alpha. Creation checks the byte count and copies the input. Packed tint is `0xAABBGGRR`. The surface shader multiplies sampled channels by the corresponding normalized tint, including alpha. An absent optional image can reserve space with a positive logical size and emits no geometry. A transparent fill can still draw a visible outline.

Use `FMonaBrush::Rounded(Fill, Radius, OutlineWidth, OutlineColor)` for a solid shape. Radius and inset stroke width are nonnegative finite logical lengths. Packet preparation clamps both to half the smaller uncut dimension. The clip remains an independent scissor. A zero radius and zero width use the ordinary square path. An outline consuming the whole interior leaves no fill. The [surface shader](../../../Engine/Shaders/Slang/MonaSurface.slang) uses local signed distances and a one-pixel coverage ramp. It partitions coverage between fill and stroke before converting back to straight alpha, including when either color is translucent.

[Box expansion](../../../Engine/Source/Runtime/Mona/Private/Styling/MonaBrush.cpp) computes shared edges once per axis. Margins are fractions of the selected source. Opposing margins may sum to one. Corners preserve logical size until they need to shrink proportionally. Collapsed destination strips disappear. Each remaining quad carries the original clip and the same immutable pixel reference.

### Drawing a paint phase

Record [FMonaDrawElement](../../../Engine/Source/Runtime/MonaCore/Public/Rendering/MonaDrawElements.h) values in a window element list. Use the static `MakeBox`, `MakeShapedText` and `MakeLines` factories. Pass `FMonaPaintGeometry` and any draw effect per call. The batcher validates each polyline as a unit. Nonfinite coordinates or invalid thickness suppress that element while adjacent layers remain visible. Line thickness is measured before the element transform. `DisabledEffect` desaturates the fill and outline tints while preserving alpha.

`FMonaWindowElementList::PushClip` intersects the current scissor with a rectangle in paint space, optionally transformed at the time of the push. `PopClip` restores the previous state. The widget publisher composes the element transform with the widget transform. It maps oblique clip planes into the inherited clip stack. The batcher intersects polygons against these planes before projecting them into the framebuffer.

Layers are local to each widget paint phase. A standalone list forms one group. Lower layer IDs draw first. Equal IDs preserve recording order. Children, foreground decoration, menus and drag feedback keep their traversal order across groups. [Material graph wires](../../../Engine/Source/Editor/MaterialEditor/Private/Graph/MMaterialGraph.cpp) use a background layer, curved polylines below the nodes and a foreground preview while linking.

Each [surface renderer](../../../Engine/Source/Runtime/MonaRHIRenderer/Private/Rendering/MonaRHIRenderingPolicy.cpp) uploads a resident image once and evicts unused entries on its next draw. Queued submissions own pixels independently of the widget tree. The submission resource table holds texture references through submission.

## Native surfaces

Launch installs [FMonaRHIRenderer](../../../Engine/Source/Runtime/MonaRHIRenderer/Public/Rendering/MonaRHIRenderer.h)
after starting the rendering thread. The renderer receives the authored shader
preparation callback once. Popups and additional windows use that renderer.
A headless host can use [FMonaNullRenderer](../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaNullRenderer.h)
and link just Mona and MonaCore. Neither module depends on RHI or RenderCore.

Each visible viewport asks its [display source](../../../Engine/Source/Runtime/MonaCore/Public/Rendering/ViewportDisplaySource.h)
to prepare the physical extent before calling `AcquireDisplayResource`.
The returned handle keeps the sampled resource alive alongside its optional
receipt until submission completes. Reusing the same paint list still samples
the current producer. Missing resources skip the draw. Only the producer adapter
and renderer know the backend type. The renderer reads the produced generation
in command order and records a successful present against a viewport identity.
Receipts can outlive the window without retaining its swapchain.

[FSlateApplication](../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp)
can register a platform window before rendering starts. Install one
[FMonaRenderer](../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaRenderer.h)
with `InitializeRenderer` before mounting retained content. The application owns
the renderer through the final window retirement batch. `AddNativeWindow`
registers a new window and mounts its root. Synthetic windows can supply
geometry without an OS handle. Existing OS handles, registrations, retired
windows and direct scene targets cannot be adopted.
Registration precedes viewport creation. Close cancels input and drops
unsubmitted data before viewport retirement.

The application collects the host and visible popup packets in drawing order
and passes one batch to `DrawWindows`. The RHI renderer submits each target
separately to preserve its resize and presentation order. Only the application thread accesses
the windows. The renderer consumes packets during this call and owns the
completion of queued work in `FinishWindowDestruction`. The
[RHI renderer](../../../Engine/Source/Runtime/MonaRHIRenderer/Private/Rendering/MonaRHIRenderer.cpp)
shares shader resources across surfaces and keeps buffers per viewport.
Direct scene targets use `CreateViewport` without surface resources.

Each window has at most one RHI viewport. Repeated creation reuses it.
Closing a window removes it from lookup immediately. [RenderCore](../Rendering/Pipeline/RenderResourceLifecycle.md#source-owned-draw-resources)
orders release after initialization and prior draws, even if the window closes
before initialization runs. The [RHI submission queue](../Rendering/RHI/RHICommandExecution.md)
releases the presentation target before native teardown, even when a scene
renderer retains a viewport reference. Failed surface setup completes the same
release before the host can retry on that window.

[FMonaNullRenderer](../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaNullRenderer.h)
supports layout, inline menus and paint without creating swapchains or
reporting presentation. It declines direct scene viewports. Tests can
specialize `DrawWindows` to inspect the same packets and must drain any
commands they enqueue before native teardown.

`AttachNativeSurface` mounts an already registered hidden top-level window before
its first viewport. The application rejects visible, retiring, foreign or
game-bound windows and windows that already own a viewport. These checks run
before surface creation. If creation fails, the application unmounts the tree
and keeps the hidden window registered for the caller.

On Windows, pass the initial client size of a retained window in logical units. Position stays in desktop coordinates. [GLFW](../../../Engine/Source/Runtime/ApplicationCore/Private/Window/GlfwWindow.cpp) scales the initial size and follows monitor DPI changes. The Windows bridge scales the current client size before adding the destination frame. Existing host windows keep their platform sizing policy. After creation, window size queries and explicit native resizes still use platform client units.

Native layout divides the client extent by the desktop scale (Windows DPI scale or one for macOS points). The root pixel scale multiplies that scale by framebuffer pixels per client unit. A 2× Retina window keeps placement and popup anchors in points while viewport positions and extents use backing pixels. Before dispatch, preparation and submission, the surface checks for geometry changes. A DPI change cancels a captured edit and invalidates any submission prepared for the previous scale. Text metrics, padding, scroll offsets and drag steps stay in logical units.

MonaCore publishes a shared, read-only [FMonaWindowElementList](../../../Engine/Source/Runtime/MonaCore/Public/Rendering/MonaDrawElements.h) of FMonaDrawElement values in paint order. It can be inspected without a window or GPU. Mona compiles [FMonaBatchData](../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaRenderBatch.h) and binds each frame into a single [FMonaSurfaceSubmission](../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaSurfaceSubmission.h). No widget or display source enters the render queue. FMonaRHIRenderingPolicy reads the submission as const and resolves artwork and text into [render-thread bindings](../../../Engine/Source/Runtime/MonaRHIRenderer/Public/Rendering/MonaResourceBindings.h). The [host](../../../Engine/Source/Runtime/MonaRHIRenderer/Private/Rendering/MonaSurfaceRenderer.cpp) acquires and presents the native target or draws over a loaded scene.

Each native window and game surface owns one [FMonaElementBatcher](../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaElementBatcher.h). The root calls `OnPaint`, visits the arranged children in order, then calls `OnPaintAfterChildren`. Each callback receives an empty list and the widget's bounds and paint clip. Invalidate the parent when its own decoration changes. A container requesting `Paint` must refresh inherited state throughout its subtree.

The root reuses clean paint phases when publishing a new snapshot. `AddCachedElements` reuses the whole compiled window while the snapshot and both logical and pixel extents match. Otherwise it compiles the current list in full.

Resolve every live viewport occurrence on each submission, including clean frames. A missing producer contributes no image or receipt. Surviving elements keep their relative order. Resolve images, masks and receipts through each batch. Resource table order is independent of paint order. An outstanding submission owns the data, resolved textures and receipts needed to finish after surface retirement. Caching must not extend widget or producer lifetimes. Batch boundaries, storage identity and the amount of recompiled geometry are implementation choices.

The [retained widget tests](../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) compare layout, hit paths and focus across full rebuilds. Equivalent frames can use different draw elements, clip chains, batches and atlas placements.

[FMonaElementBatcher::AddElements](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) applies framebuffer-to-logical ratios independently on each axis. Clip edges are clamped and rounded to the nearest pixel before computing extents. UV origin is top left. The [instance stream](../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaRenderBatch.h) carries box, image, glyph and line quads. A triangle repeats its final corner. Clipping can split an element into several instances. Batch offsets and counts are in instances. The shader generates two triangles per instance using shared endpoints and reads normalized RGBA bytes with straight alpha. Shape parameters and the secondary outline color are per instance, so varied corners and widths can share a draw. The shader multiplies sampled color by the tint. Texture and target formats govern sRGB conversion. Only batch ranges are drawn. The builder merges adjacent static ranges with equal layer, pixel scissor and compatible resources. A batch can bind one mask and one color resource. Solids require neither. Each viewport binds independently at submission. A missing viewport leaves a gap in the instance stream. Target, pipeline and sampler are fixed for a pass. No sorting or lookahead crosses another range.

`FMonaSurfaceSubmission::Resources` owns one entry per source identity. Entries reference a mask, immutable artwork page, standalone image or external texture. Use `ResourceFor(Batch.Mask)` and `ResourceFor(Batch.Image)` to look up the two slots. An unbound slot returns an empty resource. Changing the scissor or receipt does not duplicate uploads or glyph revision checks. Each FMonaRenderBatch stores a receipt index independent of its image slot. FMonaSurfaceSubmission owns the receipts. Producers sharing one texture can therefore advance independently.

Each native or game surface owns an [artwork atlas](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaArtworkAtlas.cpp). It packs groups of at least two immutable RGBA8 images up to 32 × 32 with ordered UVs inside the unit square. Map subregions to the interior and dilate one pixel on every side including corners for linear clamp at mip zero. Two 192 × 192 pages of 25 cells each bound active atlas pixels to 288 KiB per side (CPU and GPU separately). Larger, repeating, singleton and overflow images can use standalone resources outside that budget. Source assets, metadata and in-flight generations are additional costs.

Published pages are immutable. A paint list referencing any eligible member keeps the page active. New groups use free pages. Weak source identities guard against address reuse, while submissions retain retired pixels until submission. Glyph revisions remain independent. Rebuild cooked shader data when changing the binding layout.

The recorder starts each pass with unknown scissor and texture state. Failed or unpublished viewport generations skip the draw before changing either state. Unbound slots and failed uploads sample transparent black so other instances in the same draw survive. Compare each surviving draw with the last one issued. Only a changed scissor or changed texture pair needs its respective command. Restore both transparent bindings after the last draw if necessary. A later pass establishes its own state even if the first batch repeats the previous pass's last binding.

Before scene submission, resolve weak image sources from the retained paint list, including clean frames. Request the full arranged physical size for each visible image. Empty clips, absent textures and expired sources create no scene demand. The private renderer holds strong texture references in the queued submission. Each surface skips the instance upload when it reuses the last uploaded stream. A new stream gets one full discard write. After scene submission, consume each submission once. Reject stale dimensions. Only an advanced presentation serial acknowledges a consumed generation on that viewport.

The [Mona application](../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) maps the native desktop to user, device and pointer zero. Its retained roots share an input manager. `GetFocusedWindow()` returns the native leaf. `GetActiveTopLevelWindow()` follows the leaf's current parent chain. Showing a window without activation does not transfer focus. Only the focused leaf receives keyboard presses and characters. A key pressed during game capture returns its release to gameplay even after a pause. A consumed command, modal block or host loss prevents forwarding a stale release.

`GetPointerCaptureWindow()` resolves the current widget capture or drag from the focused root, a captured PIE viewport, or a native host in relative cursor mode. This query describes logical input ownership. `GetInputCapture()` instead reports device blocking for the game snapshot. An ordinary OS button grab alone does not establish logical capture.

A transfer revokes the previous owner before callbacks. A nested transfer supersedes the pending gain. Late loss notifications cannot clear the new owner. Minimizing or queuing destruction releases ownership. Retired native handles reject new activation until they expire.

`MWindow::GetWindowGeometryInScreen()` describes the client origin and extent in platform screen units. Translate a source client point to the desktop before subtracting the destination origin. For hit testing, dispatch and drag transfer, convert the destination client point to framebuffer pixels. The destination root divides by its pixel scale to route in logical units. Native pointer events retain `DesktopPosition` through widget-local routing.

`FindPointerWindow` identifies the registered window at a desktop point. The current platform hover wins when the cursor matches the query. Otherwise the application searches front to back, skipping hidden, minimized and retiring window families. A window without a mounted surface still blocks windows behind it. A retained root indexes clipped layout entries by logical cell after arrangement. It scans candidates in reverse paint order, then resolves the eligible path. Small trees and excessive overlap use a reverse linear scan.

Override `IsSelfHitTestVisible` for passive decorations. Both linear and indexed hit tests skip that widget. Its children retain their own policy. The widget still participates in layout and paint.

Hit testing is independent of capture. A retained capture can borrow motion and a left release from a shared host. It keeps coordinates relative to the captor even outside the client. A different window covering the point suppresses local hover and drop targets. Hover transfers do not activate windows. Relative game input stays with its owner.

Dedicated surfaces own keyboard and pointer input. Mona forwards physical releases to the [game handler](../../../Engine/Source/Runtime/Mona/Public/Application/MonaGameEventHandler.h) unless a tracked session command or cancelled press owns them. GLFW owns ordinary button capture. Unexpected Win32 capture loss cancels a still-captured gesture. Host focus loss, minimization and destruction also cancel interaction. The adapter routes left-button gestures, wheel events and keyboard input.

When an approved close retires the window with native and routed focus, Mona requests native focus on the surviving visible, non-minimized parent of the closing hierarchy. Background closes and shutdown leave other windows alone. A focus change during teardown takes precedence. The platform focus notification establishes keyboard ownership.

Call `SetSurfaceDefaultFocus(Window, Target)` with a mounted descendant to restore a keyboard target on native activation. The target is weak. Activation preserves existing widget focus. `MWidget::RequestFocus` changes focus inside the root only. Native keyboard ownership follows the individual window, even when several share a top-level owner. A focus gain cancels the previous retained interaction even if its loss event arrives later. Inactive surfaces discard delayed keyboard input while still forwarding physical key releases to game state.

For a dedicated game window, call `BindGameWindowInput` after native registration and before showing it. The caller owns the host command list. The focused window checks it on initial key presses. A successful action owns the rest of that key press. Other keys, independent character events and pointer events go to the game handler without entering UI input or capture. Losing focus cancels held presses and suppresses their remaining repeats and releases. The game still receives unmatched physical releases. Closing revokes the route, and late presses from a retired native window cannot run commands in its replacement.

`BindEmbeddedInput` keeps device input with the editor until the viewport takes capture. `CaptureGameInput` checks the focused host and enables the same command and game route for either destination. A release for a key or button pressed before embedded capture stays out of gameplay. `ReleaseGameInputCapture` cancels outstanding game presses in either mode and restores editor routing on the shared host. A fresh press can replace a cancelled press if the platform lost its release.

The `Mona.Surface` program is registered for Game and Editor. The authored host supplies shader preparation. Cooked hosts load the registered program directly from the shader library. Non-Shipping Launch accepts `DURIN_MONA_SAMPLE=1` for a companion window or `verify` to check native-only and synchronous modal presentation at startup. Neither is enabled by default.

### Synchronous modal windows

Call `FSlateApplication::AddModalWindow` on the game thread after renderer
initialization. Pass a new retained `MWindow` or a hidden surface already mounted by the host. `Parent` sets the
lifetime owner and defaults to the current modal when nested. `InitialFocus`
must belong to the dialog. In synchronous mode a true return means the window was admitted and
its modal session ended. Store the decision in the dialog, default it to
cancel and request destruction after accepting. Native close still passes
through the window's close request handler.

Check `CanAddModalWindow()` before entering. GLFW cannot pump events
recursively. Record requests from native input callbacks and open the
dialog after dispatch returns. Layout and submission also reject entry.
For a nested prompt, consume the request in the outer dialog's `OnTick`.
This callback runs before each modal draw and may close the dialog.
Use `GetActiveModalWindow()` to query the current innermost window.

Mona pumps platform events and presents only the active modal and its
descendants. Background input and native close requests are blocked.
Suspended surfaces keep their prepared submissions. The loop waits for
RHI submission without starting a second engine frame or advancing the
world. Work that depends on an editor tick cannot complete in this loop.
Hiding the window, destroying its owner or requesting engine exit also
ends the session. On return Mona restores the previous modal and eligible
focus target. Use a separate modeless window for ongoing background work.
A feature may release a window after application shutdown. At that point
`MWindow::RequestDestroyWindow` returns without consulting application focus.

### Slow task windows

Use `FMonaModalWindowArgs::bSlowTaskWindow` for work that must continue on
the caller. `AddModalWindow` returns after showing the window and preserves
the same modal input restrictions. Do not supply a synchronous `OnTick`.
Ordinary frames continue. While performing synchronous work, the owner may
call `TickModalWindow(Window)` between steps. This polls the platform once
and submits retained UI without starting an engine frame. It ignores requests
during dispatch or layout and requests from a covered window.

The owner requests destruction and flushes pending window destruction when
work ends. Native and inline modals retain a weak focus target for one
mount. Removing and remounting that control cancels focus return. A covered
parent cannot open floating children or commit a docking transfer. Transfers
check destination uniqueness and existing parents before releasing live bodies. See [editor feedback](../Core/SlowTasks.md#editor-presentation-and-execution)
for cancellation and presentation timing.

## Game viewport overlay

The [game layer host](../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp)
mounts the local controller's optional tree in its own root. It follows the
main viewport, scene generation, native window, world and local controller.
The host reads the current pawn each frame and sends a value to the layer.
A clean root reuses its paint list. The [game window](../Rendering/Pipeline/ViewportRendering.md#game-window-path)
still needs a submission on each scene draw.

[Sandbox](../Gameplay/SandboxGameplay.md#standalone-mona-pilot) arranges the
HUD before a dimmer and a centered scroll box. Only the modal menu receives
pointer and keyboard dispatch. The host forwards key down, key up and committed
characters to the modal root. The focused control gets the original key with
its modifiers and repeat flag. Initial focus, focus recovery and controller
traversal use Navigate. Controller Confirm and Back dispatch semantic actions
with a Gamepad source. The Sandbox menu chooses WrapSequential locally.
The host reserves F10 and offers Back to the focused control before dismissing
the menu. Opening releases gameplay capture and cancels pending actions.
Physical releases still reach game input. Closing
restores the prior input policy. Retirement cancels interaction and removes
only a pause taken by this host. Queued submissions own no gameplay objects.

## Typed styles and surface themes

### Style selection and lifetime

Each surface owns its choice of theme. A role identifies the intended use of a typed style, such as a primary button or a caption. Controls inherit their selected role from the attached surface. A local value pins the entire style even when it equals the inherited value. Changing the role while pinned takes effect when the override is cleared. Clearing resolves the current surface and role again, including after reparenting. A frame override affects only the frame. Generated captions use the parent control's label values. Custom child content retains its own bindings.

A published set is immutable. Resolve inherited values against the current publication whenever the host changes. A control must never dereference data from a retired publication. Submitted draw elements retain the image resources they need independently of the set. Once the last surface and in-flight submission release their respective references, old artwork can retire.

Style refresh may change presentation values and existing slot measurements. Preserve child identity, focus, capture, selection, editing history and model state. A theme switch must not commit an edit or start a transaction.

### Control appearance

A button combines a padded label and frame. Checkboxes and combos compose button styles with independent indicator and arrow extents. A combo owns the option role for its popup. Numeric fields compose an editable field with a range brush. Frame state selection follows effective enablement, press and hover. Keyboard focus is painted separately.

RunningOutline and PausedOutline are optional brush roles for a viewport presenting live content. Both default to no draw. A host can paint the outline at the image bounds without introducing an input layer.

### Named style revisions

[FMonaStyleSetBuilder](../../../Engine/Source/Runtime/MonaCore/Public/Styling/MonaNamedStyleSet.h) builds a single immutable revision. Supply a nonempty set name and an optional immutable parent. Repeating an ancestor name invalidates the draft. Build consumes it. The parent chain is the entire lookup path, so a publisher places its built-in defaults at the root.

Each value supplies a stable `StyleTypeName()` returning `FName`, a valid default and `IsValid()`. Artwork owners enumerate nested immutable images through `GetResources()`. Add rejects empty names, local duplicates and mismatched overrides. Invalid data uses the type default and records its local key in `GetFallbackKeys()`. Resource enumeration deduplicates images by identity across the visible entries, excluding shadowed parent values.

`FindWidgetStyle<T>` returns null for absence or type mismatch. `GetWidgetStyle<T>` returns a stable type default on failure. Both verify the declared name and native type before borrowing data. Keep the revision alive while using a result. The set warns once per key and expected type for mismatches and required misses. Optional misses are silent.

[MonaStyleRegistry](../../../Engine/Source/Runtime/MonaCore/Public/Styling/MonaStyleRegistry.h) publishes one revision per set name across modules. Register rejects duplicate live names. Find returns an owning reference. Replace requires the current revision and a successor with the same name. Unregister also requires the current revision, so stale shutdown cannot remove a newer publication. Both operations affect future discovery only. Rebuild a child to adopt a new parent. Before unloading a module, unregister its publications and release all revisions containing values supplied by that module.

Feature modules can publish their own child of CoreStyle at startup. Prefix feature-only keys with the module name. [Sandbox](../../../Sandbox/Source/Runtime/Sandbox/Private/SandboxModule.cpp) registers one revision for its game layers. The [HUD card](../../../Sandbox/Source/Runtime/Sandbox/Private/SandboxGameLayer.cpp) resolves `Sandbox.Card.Background` and `Sandbox.Card.Accent` when its style changes and paints from local brushes. The module retains its registered revision for shutdown.

Mona supplies concrete style types in focused headers such as [text and label](../../../Engine/Source/Runtime/Mona/Public/Styling/MonaTextStyle.h), [buttons](../../../Engine/Source/Runtime/Mona/Public/Styling/MonaButtonStyle.h) and [popup options and combos](../../../Engine/Source/Runtime/Mona/Public/Styling/MonaComboStyle.h). A brush can be a named value directly. Its `IsValid()` requires artwork for image and box drawing. `MImage` uses `HasValidGeometry()` so an absent optional image can still reserve its extent.

### CoreStyle defaults

[MonaCoreStyle::Get](../../../Engine/Source/Runtime/Mona/Public/Styling/MonaCoreStyle.h) returns the immutable built-in revision. Mona publishes it under `CoreStyle` on first access or desktop application creation and unregisters it at module teardown. Headless hosts can obtain it without creating a desktop application. Use that owning revision as the parent of a derived theme. The built-in revision survives closing a window or restarting the application.

[Built-in names](../../../Engine/Source/Runtime/Mona/Private/Styling/MonaCoreStyle.cpp) select the following types. Each uses its value default unless specified below.

| Entry names | Value |
| --- | --- |
| Window | `FMonaWindowStyle` with no background override |
| Label, Heading, SecondaryText, Caption, Shortcut, Status, Alert, ErrorText, OverlayText | `FMonaLabelStyle` |
| Border | `FMonaFrameStyle` |
| Button, Primary, Tool, CheckedTool | `FMonaButtonStyle` |
| Menu, Combo | `FMonaComboStyle` including popup option, arrow and shadow |
| CheckBox, Editable, Numeric, Dock | Corresponding `FMonaCheckBoxStyle`, `FMonaEditableStyle`, `FMonaNumericStyle` and `FMonaDockStyle` |
| Splitter, TreeSplitter | `FMonaSplitterStyle` |
| TableRow, TreeRow | `FMonaTableRowStyle` |
| TableScrollBar | `FMonaTableScrollBarStyle` |
| TreeExpander, Folder, SharedFolder | `FMonaIconStyle` with tree arrow artwork for TreeExpander |
| MenuBar, ToolBar, Separator, RunningOutline, PausedOutline, TreeGuide | No-draw `FMonaBrush` |
| SuccessMark, InfoMark, WarningMark, ErrorMark | Solid `FMonaBrush` values with the built-in status tints |

### Selecting named styles

Build a child of CoreStyle for a surface. Supply the names that differ from the parent. Controls inherit directly from their functional base and apply a concrete value on style changes.

```cpp
FMonaStyleSetBuilder Builder("Example", MonaCoreStyle::Get());
FMonaButtonStyle Button;
Button.Frame.Background = FMonaBrush::Solid(0xff695128);
require(Builder.Add("Primary", std::move(Button)));
Root.SetStyleSet(Builder.Build());
```

Use `"Heading"` or `"Caption"` as a label's role. Call `SetStyleName("Primary")` on a button. `SetStyle` pins a validated copy and `ClearStyle` resolves the latest selection. `SetFrameStyle` and `ClearFrameStyle` affect the frame independently. During style notification a compound widget can update its mounted child's layout. Replacing the child waits until the tree is unlocked.

### Surface publication

The desktop host selects a publisher with `FSlateApplication::SetAppStyleSource`. A window opts in by passing `GetAppStyleSource()` to `SetSurfaceStyleSource`. An existing binding retains its source when the application selects a different publisher. Independent game and preview surfaces keep their own defaults.

Select a set on an independent FMonaWidgetRoot or call `FSlateApplication::SetSurfaceStyleSet` for a registered window. Pass null to restore the built-in set. The root coalesces requests until the next layout or publication boundary. Theme changes reach the content and live popup outside input dispatch and traversal. Mounted rows inherit the current set. Detaching restores defaults for inherited roles before reuse. MonaCore delivers `OnStyleChanged` without choosing an editor theme.

Use `SetStyleSource` or `FSlateApplication::SetSurfaceStyleSource` to follow one UI-thread publisher across roots. Only the publisher writes `FMonaStyleSource::Current`. Each root adopts the current immutable set at the same boundary as a direct assignment. Calling `SetStyleSet` replaces that binding. Native surface preparation copies the published window background into the submission. An absent background preserves the renderer's clear color. Game overlays load the existing target.

[Mona Settings](../../../Engine/Source/Runtime/Launch/Private/MonaSettings.cpp) overrides preview size and opacity locally. [Sandbox](../../../Sandbox/Source/Runtime/Sandbox/Private/SandboxGameLayer.cpp) supplies its set through `IGameLayer::StyleSet` at bind time. The game host releases the set at detach.

### Brush states and dimensions

[Check indicators and arrows](../../../Engine/Source/Runtime/Mona/Private/Styling/MonaStyle.cpp) use two shared in-memory images each. The slot reserves the maximum normal and alternate extents and centers the current image. Checked or open state changes only paint. Effective disablement replaces the icon tint. Option highlight and selection belong to the option style.

An outlined frame focus brush paints a full inset ring. Other focus brushes retain the left marker or field underline. Combo popup shadows use a sliced brush expanded by its logical slice margins, clipped by the surface. The shadow stays outside layout and pointer routing.

For left markers and the caret, brush size X sets width. For underlines and the numeric range bar, size Y sets height. Set the applicable dimension when supplying a solid marker. Change only `Tint` to preserve its geometry. Caret width participates in draft measurement and horizontal scrolling. An active draft shows its caret for half of each second, starting visible after input. Pointer selection keeps the caret visible. Ending the draft cancels the subscription. Changing selection, caret or validation colors leaves the local undo stack intact.

Equal effective styles preserve the snapshot. Color and same-size art changes repaint. Padding and icon extents remeasure. Family, size, atlas mode, scale or text changes reshape the affected run. A draft preserves its layout and caret stops across unrelated remeasurement.

### Headless theme checks

The [control tests](../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) exercise focus, text coverage and style changes. [Surface tests](../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaSurfaceTests.cpp) check clipping, submitted resources and the lifetime of earlier submissions across resource replacement and host teardown.

## Common controls

Use `MWrappedLabel` inside scrollable diagnostic views. It breaks unbroken paths at shaped cluster boundaries as the available width changes. `GetText()` retains the original message for copying.

The role-based `MEllipsisLabel` constructor with alignment and padding applies
the padding override again on each style change. Center and end alignment
position the fitted run inside the allocated width. They leave the full
widget available for hit testing. Pass the same padding to row measurement.

[FMonaTreeSearch](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaTreeSearch.h) shares substring matching between Outliner, Details and tree label painting. `Match` checks the name first so a tree with optional type captions can reveal a type-only match. An empty query has no direct matches and both views show their unfiltered hierarchy. `Find` returns a byte offset or `std::string_view::npos`.

`MTreeRow::SetHighlightText` marks matching substrings in the name and caption using the label's caret stops. Matching ignores ASCII case. Resetting a released row clears the highlight. Refresh the highlight on retained rows when the query changes even if the result IDs stay the same.

Use `MEllipsisLabel` for single-line columns with a constrained width. Desired size and `GetText()` retain the full string. By default paint keeps a prefix and appends an ellipsis. `SetMiddleEllipsis(true)` gives the suffix priority and uses the remaining width for a prefix. An optional ASCII separator gives the last nonempty segment priority when the text ends in that segment. Both modes cut at the font backend’s caret stops (Core Foundation composed characters or DirectWrite clusters) and check the reshaped run including the marker. When no cluster fits alongside the marker, paint the marker alone. When even that is too wide, omit the run. Fit the current text to the allocated inner width independently of the ancestor scroll clip. Ordinary labels and editable text keep their existing clipping and caret behavior.

[Common controls](../../../Engine/Source/Runtime/Mona/Public/Widgets/MLabel.h) use UTF-8 captions. Desktop and headless applications on the same UI thread share a [font context](../../../Engine/Source/Runtime/MonaCore/Public/Rendering/MonaFontContext.h). A default widget root has its own headless session. For direct shaping or reflow outside a root, keep an [FMonaHeadlessApplication](../../../Engine/Source/Runtime/MonaCore/Public/Application/MonaHeadlessApplication.h) alive for the work. Without a session, shaping returns no run. A renderer is optional for CPU layout.

[Mona font services](../../../Engine/Source/Runtime/Mona/Private/Fonts/MonaFontServices.cpp) create a backend on first use and retry failed initialization on a later request. Desktop startup warms Windows fonts before RHI initialization. Windows uses a single-threaded COM apartment compatible with file dialogs and respects a host's existing apartment. DirectWrite and CoreText reuse native formats by family, size and weight. Keep sessions on the creating thread. Releasing the last session retires the backend and balances successful COM initialization. Completed render submissions own their resources independently.

MSeparator paints the surface Separator brush at its allocated bounds. The default brush extent describes a vertical divider. For a horizontal rule, constrain the height in a vertical box and let the width fill.

MBorder paints behind one child. `MButton::SetOnHoverChanged` reports entry and exit. Moving within the button does not repeat the notification. FMonaLabelStyle uses Padding on both axes unless HorizontalPadding supplies a separate horizontal inset. Measurement, drawing, caret hit testing and horizontal scroll use the same insets. Use a shared MButton and SetContent to supply a custom subtree. Pointer events bubble from the deepest hit to the button unless handled earlier.

A physical right press starts a gesture. A right release ends it. A context invocation requests actions for a live target and may also originate from the keyboard. For release-driven controls, retain the initiating modifiers and stable hit identity, revalidate the target on release and suppress invocation after scrolling, drag, camera navigation, capture loss or row release. A single gesture has one invocation owner. Leave left-button input independent.

The native adapter sends `RightDown` and `RightUp`. An unclaimed release on the original live leaf bubbles `OnContextMenu` with the press modifiers. A context menu is a qualified callback. Do not inject a synthetic context press. A right press outside an open stack dismisses it and resolves a new hit after layout. The scene viewport owns captured camera gestures and its release decision. Shift+F10 routes to the focused path at its center. A widget can use `PushMenu` with this logical surface point to summon through its own application.

Use the [menu stack](#menu-stack) for transient commands. Reserve background disabling for blocking interactions such as confirmation.

For a blocking card, mount MModalLayer above its background panel in MOverlay. Open takes content, initial focus, the background and a focus return target. The layer centers the card within its bounds. The layer disables the panel while open and waits for queued children to mount before assigning focus. Escape bubbles from the focused control, so a text field can cancel its own draft first. Outside presses dismiss without clicking through. Close restores the background and requests the return focus. Supply explicit action and cancel controls and validate editor targets in the caller.

`MNew<MNumericDrag>` builds a horizontal box with Auto caption and units and a Fill value. Supply unpadded strings in FMonaNumber. The field switches between its label and editor and exposes one Tab stop. The editor requests focus after the tree edits take effect. Enter and Escape return focus to the field. Tab leaves focus on the next control. Each label passes its own UTF-8 run to DirectWrite for shaping, measurement and system font fallback. Install Chinese fonts for Chinese text. Each label retains its current immutable layout, bounded to 4096 by 1024 logical pixels. The font service has no caption, digit-column or complete-string cache.

Use MScrollBox as a constrained vertical stack with direct rows. Wheel events bubble at the scroll limit. Tab and Shift+Tab traverse non-collapsed focusable widgets in tree order and reveal the focused descendant. MButton, MCheckBox and MComboBox share MPressable activation on release inside the visible clip or a fresh Enter or Space press. `MNew<MCheckBox>` accepts a caption or detached content. An empty optional value represents an undetermined checkbox. It requests false on activation and stays undetermined until the owner supplies a value. Changing the mark preserves hit geometry. Supply a literal or a binding to `SetChecked` or `SetSelection`. A request can be rejected without changing the displayed value. Use `MNumericDrag::Integer` to build bounded integer arguments or pass an FMonaNumber format with optional bounds, fractional step, display precision, caption and units. Use `GetNumericValue` and `SetNumber` for exact values. `GetNumber` converts to double for floating-point consumers. The [numeric value](../../../Engine/Source/Runtime/Core/Public/Math/NumericValue.h) carries double, signed 64-bit or unsigned 64-bit input through the handler. For `bInteger`, pass an integral initial value of the desired signedness. The text editor parses that type and stepping saturates at its limits. Display precision supports up to 17 fractional digits. `AllowSpin = false` keeps text entry available and disables dragging and arrow steps. A numeric handler returns the accepted model value. Rejecting a proposal with an empty result ends the gesture and releases capture. The [Level Editor pilot](../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) supplies its own property adapter. Drag four logical units per step or press Left or Right. The first change emits Begin and Preview. An edited gesture ends with Commit or Cancel. Returning to the original value, Escape and ownership loss restore the original value. Click without dragging or press Enter to select the full editable number. A changed, valid draft uses Begin, PreviewText and one terminal event. SetNumber silently replaces a stale draft when the source changes.

[MTextEntry](../../../Engine/Source/Runtime/Mona/Private/Widgets/MEditableText.cpp) provides the single-line draft for MEditableText and the numeric field's editor. The draft owns UTF-8 selection, local undo and redo, horizontal scroll and validation. Cut removes the selection only after a successful clipboard copy. Paste strips CR and LF and ignores empty results. DirectWrite supplies cluster positions before raster scaling, including whitespace. The fallback navigates scalar boundaries with estimated advances. FMonaStyle supplies focus, selection, error and disabled colors. Enter accepts once or leaves the rejected draft editable. By default, focus transfer accepts valid input and discards invalid input. Forced focus or capture loss cancels editing. Reusable fields can opt into `SetKeepDraftOnFocusLoss` to end pointer selection and keep the draft without committing when focus or capture is lost. Escape still cancels when handled by the field. An editable field may opt into `SetBubbleUnchangedEscape` to let its owner handle Escape when the draft matches the committed text and the field has no capture. Read-only text ignores edits.

Use `GetCurrentText()` to read the accepted draft or committed value. `GetInputText()` also includes the current preedit. Derived controls can use `ReplaceDraft` to replace the visible text and place the caret at the end without committing. Use `ResetText` on `MEditableText` for an external reset that ends editing. `SetOnTextChanged` receives that value when typing, undo, cancellation or an external update changes it. Accepting the same visible draft does not publish it again. `SetOnEditFinished` handles explicit submit or cancel after editing ends. Focus transfers keep their own destination.

[MSearchBox](../../../Engine/Source/Runtime/Mona/Private/Widgets/MSearchBox.cpp) forwards text changes to the host. The hint appears only when it fits. A press on the magnifier focuses the input. Narrow fields reclaim the magnifier space while focused or showing a query. The clear button appears when the input has text and room for the button. Focus cues read the input's focus during paint. By default Escape first reverts a changed draft, then clears a committed query, then bubbles to the host.

Use `MComboBox::FArguments` to bind an optional zero-based index and fallback text. Missing and out-of-range indices display the fallback. Only a user request calls `OnSelect`. Changing the selection from the model dismisses an open menu without invoking the handler.

```cpp
auto Picker = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"A", "B"})
    .Selection_Weak(Weak, [](auto& Model) { return Model.ModeIndex; })
    .FallbackText("Custom")
    .OnSelect([Weak](size_t Index) {
        if (auto Model = Weak.lock()) Model->RequestMode(Index);
    }));
```

Editable controls use `MWidget::AssignAttribute` when local input and the model share one cached value. The control validates the sample, compares it with the cache and invalidates when needed. A successful text commit or numeric preview updates that cache while preserving the binding. The next update reconciles it with the model. Repeated samples of the committed value preserve a text draft. An external change or switching `SetReadOnly` to true discards the draft. Numeric pointer edits keep their preview until the gesture ends. Use `MNumericDrag::SetOptionalNumber` to bind a value that can become undetermined. An empty sample displays the supplied label and retains the input type. Repeated empty samples preserve the draft. A transition to or from a common number cancels stale input. An explicit literal assignment replaces a binding, even when equal.

For short fixed option lists, `MComboBox::SetFitOptions(true)` reserves the widest option in the desired width alongside the caption, padding and arrow. The control measures its options through the current font session and reuses matching sequences. A parent may still constrain the allocation. The default measures the displayed value only.

`MComboBox` keeps focus while its list is open. The root measures the menu independently and tests it before the background. A combo inside a popup opens another menu level. Choosing a value closes only the combo list. Opening creates one row per option. Scrolling arranges the visible range. Moving the highlight never publishes a choice. Escape, an outside press, loss of focus, clipping out the anchor or removing it dismisses the menu. The outside primary press is consumed.

In a non-Shipping Windows build, set `DURIN_MONA_SAMPLE=controls` to open **Mona Settings**. Launch owns the [settings tree](../../../Engine/Source/Runtime/Launch/Private/MonaSettings.cpp). The in-memory tests compile that same builder independently of the native host. A vertical splitter separates the scrolling form from its preview. A two-column grid keeps captions and numeric controls aligned. Drag the divider, adjust size and opacity, cancel a numeric drag, reset, then shrink the window to check scrolling and focus reveal. The preview is local to this sample. Its window follows approved host destruction and can be closed independently.

### Text layout and composition

Use [Mona::ShapeText](../../../Engine/Source/Runtime/Mona/Public/Fonts/MonaTextMetrics.h) for logical extent, advance, baseline and ink bounds. The shared `FShapedGlyphSequence` computes cluster positions on demand. Use its `GetCaretStops()` for truncation and its caret and hit queries for editing. Measurement and hit testing do not generate pixels. The run holds the DirectWrite layout or Core Text lines on the UI thread. Check `IsCurrent()` before reusing a run across application sessions.

[FShapedTextCache](../../../Engine/Source/Runtime/Mona/Private/Fonts/ShapedTextCache.h) reuses independently shaped text within one UI font backend. The key combines the exact UTF-8 bytes with `SameMetrics`. The current providers measure in logical units. Width and truncation affect the chosen bytes. Tint, hover and raster scale can change without reshaping. A new backend starts with an empty cache. Cache eviction leaves live sequences usable by their owners.

Use `GetMeasuredWidth(Begin, End)` for a half-open UTF-8 range on a shaped line. It returns an advance in context and rejects cuts inside a cluster. After a break or ellipsis insertion the final line may have different kerning, joining and ink bounds. Reuse an independent layout for those exact bytes or shape them on a miss. Keep at least one complete cluster on a narrow wrapped line.

Pass a logical width to `FTextLayout::Reflow`. Call `FMonaDrawElement::MakeShapedText(Out, Layer, Geometry.ToPaintGeometry(Origin, Run->Size), Run, Effect, Tint)` with a logical paint origin. The window list retains the shaped sequence. Compile the list with the current font session on the UI thread. The [element batcher](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) uses the scale, transform and clip to resolve visible coverage. Only the resulting submission crosses the render command boundary.

[Text layout](../../../Engine/Source/Runtime/Mona/Private/Fonts/MonaTextMetrics.cpp) keeps UTF-8 positions in source order. Each shaped cluster has two visual edges and an accumulated advance. Use advances for truncation and wrapping, visual edges for hit testing, and `SelectionSpans` to paint disjoint regions in mixed-direction lines. `FTextLayout::Reflow` preserves source offsets across CRLF, LF and soft breaks. Wrapped labels paint the measured line runs. Editable and numeric drafts use the same single-line metrics. Windows intersects DirectWrite hits with ICU character boundaries. Core Text uses composed character ranges.

The [input context](../../../Engine/Source/Runtime/ApplicationCore/Public/Application/TextInputMethod.h) belongs to the focused editable field. Platform ranges count UTF-16 code units. Replacement ranges address the document and the selected range within a preedit is relative to that preedit. A new preedit replaces the current selection. Further updates replace the marked range. The candidate text and underline repaint without running search, validation or change callbacks. Accepting the composition creates one local edit. Enter or a valid focus transfer still performs the field commit. Cancelling restores the previous draft. Direct character events remain available outside composition.

[Windows](../../../Engine/Source/Runtime/ApplicationCore/Private/Window/WindowsTextInput.cpp) processes IMM composition messages and answers character-position requests. [macOS](../../../Engine/Source/Runtime/ApplicationCore/Private/MacOS/MacOSTextInput.mm) uses an AppKit text input client per window. Both convert client pixels using current widget geometry and native window coordinates. On desktop, check candidate placement while moving between monitors, replacing a selection, pressing Escape and transferring focus. Verify Chinese search, undo and clipboard operations with an active input method.

### Glyph atlas

Use logical font metrics for layout, caret placement and hit testing. Natural metrics apply when the line height is zero. Explicit line height and baseline travel with the run. A change of display scale can require new coverage without changing logical row heights or padding. Measure the full logical extent, including lines and advances outside the current clip. For oversized text, Mona draws bounded regions of the original layout at integer device offsets. Scrolling changes the visible region while the source positions and shaping context stay intact. Use the shaped run for layout and hit testing. An individual text draw can describe only part of that run.

The current font backend owns the [standalone raster cache](../../../Engine/Source/Runtime/Mona/Private/Fonts/FontRasterCache.h). It reuses whole-line and clipped masks for a live sequence at the same scale, raster offset and pixel extent. Its entry and byte limits apply independently of active submissions. Core Text uses this path for all coverage.

The [Windows glyph atlas](../../../Engine/Source/Runtime/Mona/Private/Fonts/WindowsGlyphAtlas.h) reuses coverage for a resolved face, glyph, physical size and fractional origin. All sizes share a pool of append-only pages. Record consecutive glyphs from the same page in visual order. A later return to that page starts another span. If DirectWrite rejects a glyph after an earlier span succeeded, discard the partial spans and draw the original layout as one mask for the requested region. The font backend selects the raster strategy. Widgets may rely on the measured geometry and resulting ink. A particular glyph count, page assignment or texture count is internal to the renderer. Text must remain complete after cache pressure, font changes and window moves.

[Surface preparation](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) preserves fractional advances. Direct emission switches mask bindings at page boundaries. Compose all spans in order before filtering or applying translucent tint when separate draws would change the result. The [surface shader](../../../Engine/Shaders/Slang/MonaSurface.slang) combines red-channel text coverage with foreground alpha. Ordinary images retain their RGBA samples.

Each surface tracks its own uploaded revisions. Synchronize page updates with reads during upload. Evict the glyph index for a retired page and allocate fresh storage. Keep old glyph regions and transparent borders stable while retained batches and submitted work reference them, even after the originating window closes. Bound cache retention independently of these live references. Application shutdown releases service ownership on the UI thread.

## Input and cancellation

Use [FMonaApplicationBase](../../../Engine/Source/Runtime/MonaCore/Public/Application/MonaApplicationBase.h) for one input domain. Pass the same [FMonaHeadlessApplication](../../../Engine/Source/Runtime/MonaCore/Public/Application/MonaHeadlessApplication.h) to headless roots that share focus, capture, drag operations and menus. The application must outlive those roots. Standalone roots create a private application. Set `FMonaInput::Id` at ingress and call `FMonaWidgetRoot::Dispatch` for key, text, navigation and pointer samples. Forward pointer exit and capture loss directly through `PointerLeave()` and `LoseCapture()`, including in the game layer host. Widget callbacks receive the same identity in the appropriate event. Use `GetUserFocus` and `GetPointerCapture` to query a specific owner outside callbacks. `FocusRoot` and `CaptureRoot` resolve the owning surface. The desktop adapter also applies modal, popup and game ownership before dispatch.

Send surface pixels to `Pick` and `Dispatch`. [FMonaGeometry](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) converts pixels to logical surface units once per input sample. `FMonaPointerEvent::Position` stays in those units as the event bubbles. Use `Geometry.SurfaceToLocal(Event.Position)` with the geometry passed to the current handler. The local origin is the full bounds minimum, even when scrolling clips the leading edge. Captured coordinates can be negative or outside the local size. Use `Geometry.Contains` for containment.

Use `GetArrangedGeometry()` for the widget's most recent arrangement. Sibling geometry remains available while virtual lists realize rows. Detaching immediately revokes the old geometry. A later layout must never expose another widget's geometry or stale bounds for a hidden branch.

`LocalToSurface` and `SurfaceToLocal` include accumulated layout and render transforms. `SurfaceToPixels` and `PixelsToSurface` convert units. The host supplies the desktop window origin separately.

Each pointer pairs unmodified primary presses on its surface. The first release must remain over the press handler, even if it leaves the release unhandled. The second press must hit that handler without existing capture. `OnMouseButtonDoubleClick` handles the second press. The default reply is unhandled. Controls such as `MPressable` explicitly forward to `OnMouseButtonDown`. A table row notifies its list on the second press. Release carries no double-click marker. A third click starts a new pair. Losing focus or capture, detaching the target, starting a drag or changing surface geometry cancels the candidate.

Mona compares native desktop positions before logical scaling. ApplicationCore supplies the Windows interval and half the system double-click rectangle, or the Cocoa interval with a two-point tolerance per axis. The fallback is 500 ms and two units per axis. Direct `Dispatch` callers without desktop coordinates use surface pixels and may supply time in seconds and override the thresholds for tests.

`GetFocusedDescendant` returns the current focus only inside the calling subtree. A temporary surface can retain it weakly and check membership again before requesting focus on dismissal.

`OnPreviewKeyDown` and `OnPreviewMouseButtonDown` run from root to target. Unhandled input bubbles toward the root through the applicable mouse, key, character or context menu callback. `OnFocusReceived`, `OnFocusLost`, `OnMouseCaptureLost` and `OnDragDetected` run directly on the recipient. `FMonaNavigationConfig` maps physical keyboard gestures. An explicit navigation event can request a direction without synthesizing a key.

Pointer routing uses the latest arrangement. Captured presses, movement and releases go directly to the captor, including outside bounds. Wheel events bubble along the capture path. Double clicks bubble without a second down preview. Key commands carry modifiers and repeat state. Committed Unicode scalars arrive separately at focus. SetFocus, navigation and pointer replies share a transition. The [user](../../../Engine/Source/Runtime/MonaCore/Private/Application/MonaUser.cpp) visits the old path and then the new path from root to leaf before committing focus. A shared ancestor receives `OnFocusChanging` twice. Make side effects idempotent. A redirect interrupts the suspended transition. The previous target receives FocusLost after commitment. If the destination remains current it receives FocusReceived. Further focus requests from that receipt run in a finite edit batch.

Input handlers can dispatch another input and change the tree synchronously. Removing a child releases its slot before the call returns. Reattachment starts a new lifetime. A suspended route stops when its host or leaf retires. A nested change of focus or capture can supersede an outer reply. Nested `Pick` and `GetBubblePath` use published geometry and skip retired mounts. They never enter layout recursively.

Focus and menu requests can wait until notification ends. Cancellation revokes replies immediately. Loss notifications run after traversal, including when paint hides the host. A rejected capture request never produces a capture-loss notification.

[FMonaUser](../../../Engine/Source/Runtime/MonaCore/Public/Application/MonaUser.h) owns the focus path and drag operation. Each physical pointer has a capture path and per-surface hover samples. [Widget paths](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetPath.h) run from leaf to root. A dispatch pins a temporary strong path of `FMonaArrangedWidget` values. Each node snapshots its geometry before callbacks. Weak paths store no geometry. A fresh route resolves geometry again, including drag feedback after scrolling or a surface scale change. Popup pointer paths terminate at the popup root. Focus paths reach the main content or a top-level popup opened with an initial focus target. Removing, disabling or collapsing a subtree revokes its paths before reuse. An interrupted path cannot bubble past a missing node.

The [event router](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaEventRouter.h) returns the first handler for input, navigation boundaries, drag-over and drop. Hover and drag transitions notify only the branches outside their shared ancestors, first leaving and then entering in leaf-first order. Focus and capture loss go directly to the previous owner. Deferred edits can revoke a reply before its requested capture or focus takes effect. Physical input, synthetic motion, drag detection, drag over, drop and handled focus receipts share `ProcessReply`. A keyboard focus change can supersede navigation without invalidating the pointer that requested a drag. Unhandled keys reach commands only while the original scope remains eligible.

SetEnabled controls local eligibility. IsEffectivelyEnabled includes ancestors. Disabled content still measures, paints and occludes. Pick returns the geometric hit. Dispatch trims the disabled branch before bubbling, so enabled ancestors can still scroll. Removing eligibility clears affected interaction owners and closes anchored menus. Re-enabling never restores an edit. Read-only text and locked property rows retain their own policies.

HasFocus identifies the leaf, HasFocusWithin includes its ancestors and HasCapture identifies the pointer owner. The user records the focus cause and transition version. Both pointer and keyboard focus use a visible marker. Frame colors prioritize disabled, pressed, hovered and normal states. Selection and tentative highlight have separate visuals. Text tint changes reuse the existing layout.

Each pointer remembers its last position and weak hover path on each surface. A physical sample uses the live hit grid or capture path. `Pick` and `GetBubblePath` can synchronize geometry without sending stationary movement. Layout changes coalesce per pointer until the next eligible update. Synthetic movement reconciles changed hover branches and bubbles a move to an uncaptured target. It cannot initiate a drag or drive a captured control. Hover-induced layout changes schedule further movement instead of repeating hover callbacks until stable.

Capture restricts hover to the common part of the geometric and capture paths. PointerLeave clears hover while keeping capture. LoseCapture cancels only the captured gesture, preserving keyboard focus. Host deactivation uses CancelInteraction.

Return `FMonaReply::Unhandled()` to continue routing or `FMonaReply::Handled()` to consume the event. Chain `SetUserFocus(Target)`, `CaptureMouse(Target)` or `SetNavigation(Direction)` on a handled reply. A changed mount, host cancellation, focus redirect or capture release can invalidate a pending request. A control ends capture with `ReleaseMouseCapture()` even on button up. Clear committed gesture state before returning that reply. The previous owner receives `OnMouseCaptureLost` after both voluntary release and cancellation. Call `CancelInteraction` on host focus loss. A widget owning both devices can receive both loss notifications and must terminate its gesture once.

### Popup windows

Menus, combo lists and tooltips use [CalculatePopupWindowPosition](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp).
The placement calculation uses owner-local logical units and permits a negative
work-area origin. A screen-space summon rectangle identifies the monitor and
placement independently of the widget that owns dismissal. Convert to local
units in `FMenuStack::GetPopupBounds` during arrangement. A combo button supplies a minimum
width. Point menus and ordinary pull-downs size to content. Hints reserve
space around the pointer.

Anchored popups follow the widget clip. Screen-positioned menus keep the
summon rectangle in desktop coordinates across window moves and scale changes.
The menu height limit is 80% of the available work area or inline client.
Combo lists also fit the larger side of the anchor. Scroll long menu contents
inside that allocation. Tooltips use their own sizing rules.

[FSlateApplication](../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp)
selects the monitor at the summon point or anchor and converts its work area using the owner's
scale. The root supplies that area to `FMenuStack`. The stack resolves the
chain against the host area or client clip. Arrangement consumes the bounds.
Surface preparation creates menu windows only for published native layers.
Each Win32 renderer-backed surface owns a [chain of menu windows](../../../Engine/Source/Runtime/Mona/Private/Application/MonaPopupWindows.h)
and a reusable transparent window for tooltips and drag previews. Each successful push receives an application-wide
`MenuId` that survives repaint. The host preserves the common prefix of
matching IDs. Replacing a sibling or reopening the same anchor creates a
fresh native window and viewport. A zero ID carries no native menu request.
Native ownership is fixed at creation. The desktop user controls
the active tooltip across surfaces. Each popup has a separate viewport,
batcher and GPU buffers. It never activates. Menu clicks use the native child as their source,
then pass through desktop coordinates to the owner's root. Keyboard focus and
capture stay with that root. The popup path precedes the client hit grid, even
outside client bounds. A tooltip is transparent to both platform and Mona hits.

Hiding a tooltip drops its queued frame and preserves its viewport.
Dismissal detaches obsolete menus before requesting native destruction.
Descendants hide and retire before their parents. Closing the host retires
the whole chain. `OnWindowDestroyed` revokes viewport lookup and queues
release without waiting. The application retains the native windows until
the renderer completes `FinishWindowDestruction` with one render flush for
the batch. Surface preparation drains pending batches before allocating a
replacement popup and before returning to scene submission, including when
the last surface closed. Only surface hosts participate in the preparation
snapshot. If a native menu window or its viewport cannot be created,
the application dismisses the failed menu and its descendants by menu ID.
An open parent keeps its native window. Normal dismissal restores focus
to a live invoker when appropriate. Failure at the root closes the chain.
A failed tooltip or drag preview uses inline painting independently.

The [renderer](../../../Engine/Source/Runtime/MonaRHIRenderer/Private/Rendering/MonaRHIRenderer.cpp)
coalesces framebuffer resize notifications. Returning to the submitted extent
cancels a pending resize. Before a retained draw, the window's cached framebuffer
size takes precedence over an earlier event. Zero-sized and stale frames are
skipped. A real change still drains outstanding draws before RHI resize.

Enable `Trace` for Mona and VulkanRHI to follow normal popup and swapchain
lifetimes. Correlate the popup creation record (`owner`, `window`,
`type`, `depth`, `menu`) with the viewport creation record by `window`. Match
`viewport` to Vulkan's `Swapchain ready` record and `swapchain` to an
invalidation. Addresses can be reused after retirement. Read records in
order and track each viewport's generation. Match `platform` to GLFW teardown.

All `Us` fields measure elapsed CPU microseconds. `nativeUs` covers popup
setup through native registration. `createUs` covers the synchronous viewport
call, including dispatch. Within it, Vulkan reports `queueUs` from scheduling
to execution, `surfaceUs` for surface creation and `swapchainUs` for initial
swapchain preparation. Vulkan destruction separates `waitIdleUs` for
presentation and graphics completion from `releaseUs` for swapchain and
surface cleanup. These intervals can overlap the batch flush. `destroyUs`
covers GLFW teardown when the last platform reference drops.

`flushUs` measures the render
command flush for a resize or retirement batch in microseconds. `resizeUs`
covers the synchronous resize call in microseconds. `waitIdleMs` measures the swapchain idle
wait in milliseconds. An out-of-date present can still occur when an old
frame is in flight during a native resize.

Direct roots and hosts without native popup support use the same placement
rules inside the client. A host providing an external work area must present
the returned popup layer separately. Its bounds are owner-relative
and its immutable elements use popup-local coordinates. Removing the work
area restores inline painting. Use `GetMenuCount()` and `GetPopupLayer(Depth)`
to present the active chain in parent-first order. Depth zero is the root menu.
The entire chain shares the work area selected at the root summon point or anchor.

### Menu stack

The application owns one [FMenuStack](../../../Engine/Source/Runtime/MonaCore/Private/Application/MonaMenuStack.cpp).
The supplied path's leaf takes precedence over the parent widget. The live
mount path of that leaf establishes the lifetime of a root menu. For an independent
summon point the owner need not take keyboard focus. Validate the path again
before deferred attachment and discard requests whose owner has disappeared.
A valid parent menu establishes the lifetime of a submenu. Restore focus only
to a live invoker and respect focus assigned by the chosen command.

Use `FSlateApplication::PushMenu` with an owner and a leaf-first widget path
(or an empty path to resolve the owner), content, desktop position and effect.
The root push selects presentation once. Hosted roots stay inline.
Submenus inherit the chain method. `EPopupMethod::UseCurrentWindow`
keeps the chain inline.
A rejected request returns an empty handle. A deferred push that loses its
owner retires its handle. `IMenu::Dismiss` targets that instance and broadcasts
`GetOnMenuDismissed` once. `PushHostedMenu` returns the content for an
`IMenuHost` to mount and paint. The host removes it on dismissal.

An interactive `ShowPopup` starts at a focused anchor or transfers between peers.
Programmatic `SetIsOpen` can request focus for a specific user. Its root arranges and paints the chain
for both native and inline presentation. Another root can dismiss it with
an outside press. Native close targets a menu ID and removes that branch only.
The desktop user's tooltip target follows the pointer across hosts and clears
when a menu opens.
By default the anchor keeps keyboard focus. A top-level anchor can pass
a focusable descendant of the popup to `ShowPopup` for controls such as
search fields. The root transfers focus after mounting the popup. Focus
can move within that subtree. Leaving it closes the popup. The caller
can request focus on the anchor when confirming or cancelling.
A row inside a mounted menu can push a child without acquiring focus.
Pushing a sibling replaces the old branch. Dismissal removes descendants
before their parents. Deferred dismissals target the original popup instance.
Submenus prefer the right edge of the row and flip left when space is limited.
An outside primary press dismisses the chain and consumes the press. A right press can start a fresh gesture after dismissal.

Build levels with `FMenuBuilder` and headings with `FMenuBarBuilder`. Use
`BeginSection` and `EndSection` for groups. `MakeWidget` creates an
`SMenuPanel` with `SMenuEntryBlock` rows. Empty groups and redundant
separators are suppressed. `AddSubMenu` defers child construction until
the branch opens. Use `MNew<SComboButton>` for a fresh widget on each open.
`AddSearchWidget` focuses a filter above the results. It can filter the
entries by label and section or call a domain-specific ranking function.
Up, Down and Enter operate on the results without moving text focus.
Check actions can stay open. Closing actions run after stack dismissal and
focus restoration so a replacement popup can take focus.

Editor modules can register and extend named menus with
[UToolMenus](../../../Engine/Source/Editor/DurinEd/Public/ToolMenus.h).
Pass transient targets through `FToolMenuContext` to `GenerateWidget`.
The generated rows check the definition chain and context lifetime at use.
Keep persistent definitions free of captured selections.

Use `MNew<SMenuAnchor>` with `Entries` for a fixed menu or `OnGetEntries` to build
the entries each time the menu opens. Supplying both sources rejects construction. Use
`FMenuEntryBlock::FromCommand` for a mapped command or supply an `FUIAction`
for a direct action. Each row resolves its `SubMenu` once when its level opens.
The main frame shares these definitions with the overflow menu. Open rows bind
their action state through Mona attributes. A row hides its shortcut when the
label and shortcut cannot fit together. Hiding or disabling a parent closes
its branch. Hover, Right and Enter open a child. Left and Escape return one level.
Leaf activation checks the current path and captured target before dispatch.

Use a [FMultiBoxBuilder](../../../Engine/Source/Runtime/Mona/Public/Framework/MultiBox/MultiBoxBuilder.h)
per window. Add named command sections with `AddSection`. Keep the handle
returned by `Extend` for the lifetime of the contribution. Dropping its last
reference revokes commands even in open menus. Build a fresh snapshot after
adding extensions. `MakeMenu` reads one section and `MakeToolBar` projects
the sections in order using a caller-supplied tool factory. The overflow
menu reads the clipped commands when opened. The factory owns editor icon
and style choices. See the [workspace bars](../../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceBars.cpp).

Register headings with [MMultiBoxWidget](../../../Engine/Source/Runtime/Mona/Public/Widgets/MMultiBoxWidget.h)
using `AddMenu` and `SetOverflow`. The bar derives its open menu from focus and
the mounted branch. A press on another enabled, arranged heading in the same
bar reaches that heading directly. Hover switches immediately while a menu
is open. The first click after a hover switch keeps the new menu open.
Left at the top level and Right on a leaf cycle through available headings.
Opening a child or returning to its parent takes precedence.

During menu interaction, native pointer entry routes the current position
even when no motion follows. The user tracks the native window under the
pointer separately from the shared surface so a delayed leave from the owner
cannot clear the new popup hover.

Submenu hover changes run once on the next root update. A submenu opened by hover
gets a 500 ms period during which a quick sweep can replace it freely.
After that, moving toward the open submenu while entering a sibling row
postpones replacement or closure for 500 ms. Click and keyboard opens skip
the initial period. Direction uses the actual child position after placement
and horizontal pointer motion at row entry. Zero horizontal motion counts
as rightward, following Slate's menu entry behavior.

The stack keeps one weak pending row per root. Movement within it preserves
the original deadline. Leaving the row, changing its model or issuing an
explicit command cancels the request. Expiry checks the current hit and
command path before changing the branch. Direct hosts should honor
`GetWakeSchedule` deadlines even while the pointer is stationary.
For deterministic replay pass the same monotonic time base to `Dispatch`
and the second argument of `Update`.

### Tooltips

Use `Widget->SetToolTipText("Save", "Ctrl+S")` for a label with an optional
shortcut. An empty label clears the explicit description. For custom content,
pass a shared immutable `FMonaToolTip` to `SetToolTip`. Its `MakeContent`
factory must return a fresh detached non-window widget. Capture model owners
weakly, keep construction side-effect free and replace the description when
its meaning changes. An ellipsized label supplies its full text when clipped
unless the caller provided a description.

[MonaCore](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp)
finds the nearest provider from the physical hit toward its ancestors. Disabled
controls can explain an unavailable command without becoming input targets.
Removal, popup changes, a new press, keyboard input, wheel input, capture loss
or pointer departure revoke the candidate. Another move can start a new wait.

The retained application owns one [presenter](../../../Engine/Source/Runtime/Mona/Private/Widgets/MToolTip.cpp)
per user. A new source waits 150 ms and movement postpones opening until the
pointer has rested for 50 ms. The visible hint follows the pointer. Capture,
dragging, menus and hidden cursors suppress it. A separate visual tree inherits
the surface theme and scale. The native path publishes a separate popup layer.
Inline presentation appends the hint to the host snapshot and caches the result.
Hosts driving a root directly can call `FMonaToolTipPresenter::Update` with
monotonic seconds after the root update. Advance the owner root at the scheduled deadline before querying the presenter. Close the presenter on owner changes.
The hint remains non-interactive in both modes.

### Command lists

Command registrations supply optional normal and checked labels. `GetLabel` falls back to the registered name. Display `ActiveChord.ToString()` for a current keyboard hint. An unbound chord produces an empty hint. For display, `QueryActionState` reads visibility, enablement and check state from one binding and one captured target. A hidden entry skips the remaining queries. A disabled toggle can still show its value. Keep presentation callbacks side-effect free. Visibility controls presentation. Command dispatch rechecks execution permission.

[MEditorTool](../../../Engine/Source/Editor/EditorStyle/Public/EditorToolbar.h) accepts the same command or direct action as a menu row.
Use its `FArguments` to constrain visibility and enablement for the host.
The button binds the action state once and tracks the active chord separately.
The toolbar owns the compact layout decision. Bind `Compact` to that decision
so a width change can hide captions while keeping the actions available.

[SMenuAnchor](../../../Engine/Source/Runtime/Mona/Public/Widgets/SMenuAnchor.h) retains keyboard focus for command menus and value combos. Each level owns its scrolling and highlight. Up and Down skip unavailable entries in the deepest open menu. Supply a capture callback for document-scoped menus. Changing targets invalidates the open menu even if the earlier document becomes active again. Combo selection remains owner-controlled.

Register command definitions once per workspace with [FInputBindingManager](../../../Engine/Source/Runtime/MonaCore/Public/Framework/Commands/InputBindingManager.h). Register parent contexts first. Names are unique within each context. A default chord cannot collide with defaults or active chords in the same context or its ancestors and descendants. Unrelated scopes can reuse chords. `FindCommand` searches one named context. `ResolveChord` starts with the active context and follows its parents without visiting siblings. A registration identifies a command. The receiving action list decides whether it can run. Set up separate command lists for those scopes.

`SetActiveChord` checks live conflicts before changing the binding. Pass an empty chord to remove keyboard access or the command's `DefaultChord` to request restoration. A conflict leaves the previous binding intact. Remove child contexts first. Unregistering a context or destroying its manager retires all its handles. Reusing the same names never reactivates old mappings.

Map registered handles to actions on [FUICommandList](../../../Engine/Source/Runtime/MonaCore/Public/Framework/Commands/UICommandList.h). Use `TryMapAction` when the caller needs a result. Both it and `MapAction` reject missing or retired commands, duplicate local mappings, duplicate active chords and missing executors. Keep `IsVisible`, `CanExecute` and `IsChecked` read-only. Change mappings, shortcuts or the active target outside these queries. Use `QueryActionState` for presentation and `CanExecuteAction` for eligibility. A list can use `SetSelectAllCommand` to override its default Ctrl+A.

Pass unhandled chords to `DispatchChord` or invoke a live handle with `Dispatch`. Both return `EMonaCommandResult`. Only `Absent` permits further editor lookup. A disabled match, prohibited repeat or stale target returns `Blocked`. `Executed` means the callback ran. An operation can still decline a save or a play request. `ProcessCommandBindings` and `TryExecuteAction` report only execution. Use `FindCommand(Context, Name)` on a list to retrieve its currently mapped handle.

Provide one weak parent at construction. A scope can capture a validity check for its initiating target. Queries and dispatch check the current target before looking up an action. Pass the original target check to `Dispatch` or `DispatchChord` when input routing or a menu can outlive that target. Removing an action from its own executor leaves that invocation intact. A later registration with the same name has a distinct handle.

On macOS the native Mona surface maps Command without Control to Control for retained shortcuts, preserving Shift and Option. Game input keeps physical modifiers. The widget root snapshots the nearest `GetCommandList()` on the focus path. The focused widget and navigation get first refusal. A popup, pointer capture or focus redirect prevents fallback. A native window can supply the outer command source and a vetoable activation handler.

### Drag and drop

The application selects one active user drag per domain. The user records the initiating pointer, weak target path and scroll handler. Other pointers cannot move or release that gesture. The [root drag router](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaDragDrop.cpp) schedules scrolling and paints the clipped preview on the current surface. The [headless tests](../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) exercise source release, nested targets, cancellation and reentrant teardown.

1. Return `FMonaReply::Handled().DetectDrag(Target, Button)` from a button press. Add `CaptureMouse(Target)` when the control needs events outside its bounds. Once motion reaches five logical units, the user routes `OnDragDetected` once to the original mount. Return `FMonaReply::Handled().BeginDragDrop(Operation)` to begin. The initiating button ends the drag on release. Use `EndDragDrop()` to cancel it from a handled reply. A table row supplies the payload through `CreateDragOperation`.
2. Derive a payload type from `FMonaDragDropOperation` and create an instance for each gesture. Copy stable IDs and any required model context before returning it. The operation owns the gesture after capture loss. The source may be detached or reused immediately. Revalidate the IDs against the destination model at drop time.
3. During a drag, normal hover and keyboard navigation pause. `OnDragLeave` and `OnDragEnter` run on the changed portions of the hit path. Read the typed payload using `Event.GetOperationAs<T>()`. `OnDragOver` bubbles from the eligible leaf until a handler returns a handled reply. The operation receives that result in `OnDragged`. Its optional `OnPaint` can append a clipped preview above content and popups without adding a hit target.
4. On release the root resolves the live path and clears the active operation before invoking target `OnDrop`. A handled reply accepts the drop and stops bubbling. Hover feedback does not commit a drop. The root balances remaining leave notifications and calls the operation's `OnDrop` exactly once with `Accepted`, `Rejected` or `Cancelled`.

`PointerLeave` clears the drag path and hides the preview while preserving the operation for re-entry. Escape, semantic Back, `CancelDragDrop`, host capture loss, interaction cancellation and root content replacement cancel an active drag without dropping. Target removal withdraws that branch only. During a drag the root checks the source guard on each update, even with a stationary pointer. An expired tree snapshot cancels the gesture and clears its preview. Releasing a source row leaves a current snapshot usable. Use `IsDragDropping()` to distinguish an active operation from ordinary widget capture. The application query covers the whole desktop user. The root query identifies the surface currently routing the operation.

The [application](../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) keeps native capture and keyboard focus at the source. It resolves the physical hit again on the threshold move, each subsequent move and release. A transfer withdraws the old weak path using the current pointer in the old window, then projects the same desktop position through the destination scale. Only the destination receives drag feedback and paints the preview. Outside retained surfaces the path is empty and release rejects the drop. Closing the active destination, losing source focus or losing native source capture cancels the gesture. Only retained roots in the same session can transfer a drag. Native file exchange and drops into unmounted windows are unsupported.

### Focus and navigation

The root pins the focus path for navigation and reveal. A target must support keyboard focus and remain attached through enabled, noncollapsed ancestors. Offscreen widgets can receive direct or sequential focus. Popup content is a separate pointer tree. The combo anchor retains keyboard focus. A queued RequestFocus is weak and revoked on subtree cancellation, including detach followed by immediate reuse.

[Navigation](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaNavigation.cpp) gives controls first use of raw key events. A handled key-down or semantic action can request a direction through `SetNavigation`. Otherwise only an unhandled key-down falls back to Tab, Shift+Tab or plain arrows. Control, Alt and Super combinations remain available to shortcuts. Key-up and Character never trigger fallback. GetAction maps unmodified Enter and Space to Accept and Escape to Back. Controls own activation, repeat, editing and cancellation. Capture or a focus redirect prevents another movement for that key. Hosts can call Navigate directly for a direction.

FMonaInput identifies Keyboard, Pointer, Gamepad or Direct origin. Raw key and pointer events infer the source when constructed. Use EMonaInput::Action with an explicit source and Accept or Back for device commands. Leave Key at None. Actions follow the focus path and never update pointer hover. Text and number editors use IsSubmit and IsCancel to keep Space available for text. Accepted semantic text commits report EMonaTextCommit::Accept separately from Enter and FocusTransfer.

Navigate defaults to Direct. The source follows a navigation request through OnNavigation and the resulting focus notifications. FocusCause describes how focus changed independently of the originating device. A separate programmatic focus request starts a new transfer.

OnNavigation is a read-only query from the leaf upward. Escape continues the search for a boundary. Stop confines movement to the subtree and consumes a failed search. Wrap also retries from the opposite edge. WrapSequential confines both arrow axes and Tab to a cyclic child order. Up and Left use Previous, Down and Right use Next. Explicit names a weak destination subject to the same eligibility checks as SetFocus. A modal host should focus inside its subtree and set a boundary there. A painted shade alone cannot define a navigation scope.

Tab follows child order and wraps at the surface. Reverse Tab walks the same order backwards. Arrows scan the current arrangement within the boundary. Candidates need positive perpendicular overlap and a facing edge beyond or touching the source edge. The nearest edge wins, followed by greater overlap and then reverse paint order. An arrow miss at the surface is unhandled. The search uses clipped logical rectangles.

Up and Down search inside the nearest vertical scroll owner first. After a spatial miss the owner can continue to an unarranged focus stop in tree order. At the edge of a fixed-height list, navigation requests one adjacent index in the current data generation. The root reveals its projected row bounds, settles layout and searches the realized row from the leading or trailing end. Lists with virtual Tab traversal enabled repeat this search until they find a focus stop or reach the boundary. A new data generation, owner loss, capture, cancellation or a competing focus transfer revokes the request. A one-row viewport can release the source during this operation. The destination always comes from the requested index after layout.

Direct and navigation focus queue weak descendant requests for the scroll owners on the path. Each owner projects the target during layout. If an ancestor scrolls a clipped viewport into view, the inner viewport can continue on a later layout. Read final offsets after layout. A visible target stays put. An oversized target aligns at the top. `MScrollBox` accepts optional reveal padding in logical units, capped at half the spare height. Pointer focus and subsequent wheel movement do not schedule a reveal. Responsive containers may call `RequestRevealFocus()` after replacing slot geometry in `UpdateChildrenAfterLayout`. Reveal follows the current focus without sending focus notifications and stops when scrolling cannot make progress. Editable text keeps its own caret scroll.

During `OnArrangeChildren`, a non-null `Arrange.Query` requests bounds for a single measured child. Return them through `Arrange` without publishing geometry, consuming pending scroll commands or modifying interactive state. Allow a temporarily clipped popup anchor to settle before dismissal.

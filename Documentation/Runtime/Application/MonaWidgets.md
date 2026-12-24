# Mona Widgets

Summary: MonaCore retains widget geometry and logical paint output per surface and routes input through the same tree.

Modules: MonaCore, Mona

Last reviewed: 2026-12-23

## Ownership and window modes

An application-thread [FMonaWidgetRoot](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetRoot.h) holds one shared content widget. Panels own ordered children and compound widgets own one slot. Each [MWidget](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) tracks its parent weakly and its root separately. Detach before moving a subtree between roots. Internal child links survive detachment. A native window can be the root content but cannot occupy a child slot.

[MWindow](../../../Engine/Source/Runtime/Mona/Private/Widgets/MWindow.cpp) accepts either a retained tree or a persistent immediate callback. Clear the current mode before switching. Immediate dispatch keeps the same closure alive through self-removal. The editor uses this path and `MViewport::DrawImmediate` for live previews. A root produces logical boxes and image references without starting an application, backend or GPU.

## Layout and publication

Call `SetSurface` with logical extent and positive pixels per logical unit. Measurement runs bottom-up and arrangement runs top-down. A collapsed subtree contributes no size, paint or hit entries. Effective clips intersect ancestor bounds and include minimum edges while excluding maximum edges. Picking searches in reverse paint order. GetArrangedWidgetCount reports the last visible arrangement including the root and any popup. Detached, fully clipped and pooled rows do not count after arrangement.

[Compound widgets and panels](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) keep one ordered child list. Each child has a weak parent, an FMonaSlot for padding and alignment, and placement data determined by the panel type. Call `AddChild(Child, Placement, Slot)` or `SetSlot(Child, Placement, Slot)` on a typed panel. SetSlot replaces both values. Deferred edits validate ownership on application. Removal clears both values. Compound widgets take only the common slot. Start, Center, End and Fill apply inside padding.

[MSizeBox](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaLayout.cpp) measures one child. SetConstraints takes width and height independently. An explicit override, including zero, takes precedence over limits. Otherwise the padded desire is clamped to optional minimum and maximum. Missing or collapsed content measures zero. The parent still controls the actual allotment. Use a non-Fill parent alignment to honor a smaller desired extent.

MHorizontalBox and MVerticalBox measure the sum of constrained child sizes on their main axis and the cross-axis maximum, including visible padding. During arrangement Auto reserves its clamped desire. `FMonaBoxSize::Fill(Weight)` requests a weighted share of remaining space with a zero basis. Each share is clamped independently. StretchContent starts from the clamped desired size and distributes the residual by grow weight or by shrink weight times basis. After a clamp, redistribute among unfrozen content items for up to five passes total. Unused space stays at the end. Hard minimums and oversized Auto slots can overflow and are clipped by ancestors.

MOverlay uses signed Z order and stable insertion order for ties. Higher layers paint later and pick first. Changing Z preserves the logical Tab sequence and the separate root popup. MGridPanel takes a zero-based FMonaGridCell. Positive spans must end within 4096 tracks per axis. Each track takes the maximum of the padded contributions divided by span. SetColumnFill and SetRowFill distribute remaining space by weight. Zero restores Auto. Empty gaps inside the occupied range may take fill. Spanning cells use shared prefix edges.

[MSplitter](../../../Engine/Source/Runtime/Mona/Public/Widgets/MSplitter.h) creates a fixed sequence of panes and retained handles. A missing share reserves the pane's desired length subject to its minimum. Fractional panes divide the remaining space after visible handle thicknesses. When minima fit, a short pane borrows from earlier fractional panes first, then later ones. Otherwise the splitter keeps proportional lengths and disables dragging. Collapsed panes keep their original indices and consume no space.

Only two adjacent visible fractional panes can resize together. Splitter.HitWidth centers the hit region on the painted strip. The handle captures the pointer and previews from the press geometry. GetShare returns committed values. An accepted release, including one outside the surface, reports both pane indices and new shares once. The host owns persistence. Loss of capture or a change to the visible tracks, bounds, scale or handle metrics discards the preview. Palette changes preserve capture.

Use change-aware setters outside traversal. Desired-size inputs, tree edits, collapse and pixel scale changes invalidate measurement, arrangement and paint. A logical resize at unchanged scale, alignment, weight or Z changes require arrangement and paint only. Color changes invalidate paint alone. `Pick` and input dispatch refresh stale geometry without publishing paint. `Update` returns the same immutable snapshot while clean. `GetSnapshot` only reads the last publication. Snapshot reuse says nothing about GPU uploads or presentation.

Mounted containers with dynamic children update their child set after arrangement, outside tree traversal. The root repeats layout when those edits invalidate geometry. A fully clipped or collapsed container receives an empty clip even when an ancestor skips its arrangement.

### Table viewport and pinned header

[MTableViewBase](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MTableViewBase.cpp) owns a vertical, fixed-line viewport in MonaCore. A derived view supplies the line count and implements `RegenerateItems(begin, end, reset)` for the half-open range intersecting the current clip. A clipped view receives an empty range. The view decides how lines map to items, which widgets survive and how to resolve a pending scroll target. Keep the published line count nonnegative. `RequestListRefresh()` invalidates outstanding navigation requests and coalesces refreshes until layout. `IsPendingRefresh()` indicates an unpublished change.

The body owns the offset in logical units. `GetScrollMetrics()` reports the offset, viewport height and full content height, including unrealized lines. `Position()` maps the available travel to 0–1 and `ThumbFraction()` reports the visible proportion. `SetScrollOffset` and `ScrollBy` return whether the offset moved. Wheel input can bubble at either limit. Focus reveal, drag scrolling and manual scrolling share the same bounds. `SetOnScrolled` reports changed offsets after row regeneration, coalescing intermediate moves. The callback can publish another snapshot.

In Mona, mount [MTableView::Create(body, header)](../../../Engine/Source/Runtime/Mona/Public/Widgets/MTableView.h) in a vertically constrained slot. Pass detached widgets. The optional header stays above the scrolling body, with the same available width as the rows. `EMonaTableScrollBar::Auto` reserves a strip only when content overflows. `Always` keeps that width reserved and `Hidden` leaves scrolling available without the bar. Configure thickness, minimum thumb length and brushes through the `TableScrollBar` style. A track click pages by the body height. Thumb dragging preserves list focus and selection. Hiding the bar or changing its travel during a drag releases capture. A bare `MListView` remains usable without a frame.

### Virtual list identity and data sources

[MListView](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MListView.cpp) realizes fixed-height rows in the clipped viewport. The model owns item values, sorting and filtering. Choose one binding mode when constructing the view.

- For an index generator, call `RefreshItems(count)` when the data changes. Indices identify positions until the next refresh. Each refresh discards the old bindings, even at the same count.
- For stable items, pass a snapshot and a generator taking `FMonaListItemId` and a detached recycled row. `FMonaListItemsSource::Create` copies an ordered span of unique nonzero 64-bit IDs and builds a reverse index. Empty snapshots are valid. Zero, duplicates and counts beyond int32 return a null snapshot. `RefreshItems(snapshot)` rejects null and mismatched binding modes without disturbing the current view. Multiple lists can share a snapshot while keeping independent row widgets and scroll offsets.

Keep IDs stable across sorting and filtering. Use `FindIndex` on a snapshot for the current position. Bind callbacks to IDs by value and resolve the current model value when invoked. Publishing the same snapshot again is a no-op. Publishing a different snapshot preserves mounted rows with surviving IDs in the new viewport. The list adjusts its offset to keep a focused row at its previous screen position within scroll limits. Its exact focused descendant, draft and capture survive without another generator call. Removing an item, hiding the list or scrolling a row out cancels ownership before reuse. Returning an item later does not restore a cancelled interaction.

Update a retained row directly for a value-only change. Use `RebuildList()` to discard all bindings on the next layout, including when switching to a different model that reuses numeric IDs. A generator must fully bind the recycled row or return another detached widget. Generation failure stops insertion at that edge. A snapshot refresh keeps only the contiguous prefix up to a failed insertion. A later layout can retry. A replacement published during generation supersedes the unfinished binding.

`GetVisibleRow(index)`, `GetVisibleRow(id)` and `GetItemId(row)` describe mounted direct rows. A pending refresh revokes the previous mapping. Row pointers can refer to a different item after layout. `RequestScrollIntoView(id)` schedules local scrolling on the next visible layout without assigning focus. It follows the latest order and takes precedence over focus anchoring. Removal, a rebuild or a subsequent manual offset change cancels it. A clipped ancestor may still limit visibility.

### Virtual list selection

Stable lists own a [selection model](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MListSelection.h) per view. Selection defaults to `None`. Enable `Single`, `SingleToggle` or `Multi` with `SetSelectionMode` after publishing a snapshot. Index generators cannot enable selection. Moving from multi to single preserves a sole selected item and clears ambiguous selections. Disabling selection clears the selector, range anchor and membership and releases the list's own focus.

Read `GetSelection().IsSelected(id)` when painting a row. The selector identifies the keyboard position and can point at a deselected item. Keyboard focus belongs to the list or a descendant independently. A selection change invalidates paint without rebinding rows. `GetSelectedItems()` enumerates selected IDs in the current display order, including unrealized items. Refresh prunes removed IDs, selector and anchor synchronously. Reordering and rebuilding preserve surviving IDs. Before switching identity domains with overlapping IDs, disable selection, replace the snapshot and rebuild the rows.

- `SetSelection` replaces membership. `SetItemSelection` adds or removes an item. In multi mode, `SetItemsSelection` validates a whole batch before changing membership. Direct changes and `ClearSelection` preserve the multi-select cursor and anchor. `SelectRange` uses the current display order from the anchor (or first item) through the requested endpoint, optionally adding to membership.
- Selection commands return whether membership changed. `SetOnSelectionChanged` receives the live model and cause once per membership change. A callback may publish another snapshot or change selection synchronously. Copy IDs before making nested changes if the previous set is needed.
- An unhandled primary press selects a mounted row and requests list focus. Single-toggle permits deselection. In multi mode Ctrl toggles and Shift adds a range. Child controls have first refusal. Plain widget rows select on press. Table rows can defer a change until release.
- With list focus, Up, Down, Home and End move the selector and request scrolling before notification. Multi-select Ctrl navigation adds an item, Shift replaces the range and Ctrl+Shift extends it. Ctrl+A selects all. Accept selects the current item, toggling in single-toggle mode. Ctrl+Space toggles in multi mode. Tab and focus transfer alone leave membership unchanged.

### Tree views

Build an immutable forest with [FMonaTreeItemsSource::Create](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTreeView.h). Each entry carries a stable nonzero ID, a parent ID (zero for roots) and a selectable flag. Parents may appear after their children. Input order determines root and sibling order. Duplicate IDs, missing parents and cycles reject the entire snapshot. Use `Find` for parent, depth and ordered children.

Each `MTreeView` starts collapsed and owns its expansion state. `GetTreeItemsSource` returns the full forest. The inherited `GetItemsSource` contains the visible preorder, including offscreen nodes. The list virtualizes this order using the same fixed-height rows, selection, scrolling and drop zones as a flat list. Publish replacements through `RefreshTree`. Surviving branch IDs retain expansion across moves. Removed nodes and new leaves lose expansion. The tree rejects flat source refreshes.

- `SetItemExpansion` changes one branch or its entire subtree with the recursive flag. Ordinary collapse preserves descendant expansion. `ClearExpandedItems` resets all branches. Each operation publishes one projection before reporting changed branches through `SetOnExpansionChanged`. A replacement snapshot during a callback cancels remaining notifications for the old snapshot.
- Selection and ranges follow the visible order. Collapse immediately prunes hidden membership, selector and anchor. `RequestRevealItem` expands ancestors and requests scrolling without selecting the target. Use `RequestScrollIntoView` for an already visible ID.
- With selection enabled and the tree focused, Right expands or moves to the first selectable child. Left collapses or moves to a selectable ancestor. Shift+Right and Shift+Left expand and collapse a branch recursively. Up, Down, Home and End use list navigation.
- Place [MTreeExpander](../../../Engine/Source/Runtime/Mona/Public/Widgets/MTreeExpander.h) in an auto-width slot before a row label or inside the tree column of a multi-column row. It reads the bound row ID after layout, reserves indentation and arrow space even for leaves, and consumes arrow presses without selecting the row. Shift-click changes the entire subtree.

### Tree drag and reparenting

Enable selection, generate table rows and call `MTreeView::SetOnReparent(Accept, CanDrop, HoverSeconds)`. Clearing `Accept` disables built-in tree dragging. The default row handlers forward to the owning view, including multi-column rows. Custom drag overrides take precedence. Each gesture moves the pressed node and its whole subtree within the same view, even in multi-selection mode. Replacing the forest invalidates the gesture. Scrolling, recycling rows and changing expansion preserve it.

- `FMonaTreeItemsSource::ResolveMove` returns an optional move with the source ID, target ID, zone, destination parent and zero-based sibling index **after removal**. Above and below insert beside the target, including at root level. Onto appends to its children. Self drops, cycles, missing IDs and unchanged positions are rejected. The query follows parent links and uses cached sibling indices, independent of visible row order.
- `CanDrop` optionally restricts structurally valid moves. Keep it free of side effects. The row queries it again at release with the final pointer position. `WithMove` checks the destination and builds a new immutable forest without changing the original. Only the release handler calls `Accept(Move, ProposedTree)`. Return false to reject or store the proposal in the backing model and return true. Let the view publish the snapshot. It opens an onto target before reconciling selection so moved descendants stay visible.
- Continuous accepted hover over the center of a collapsed branch expands it after 0.5 seconds by default. The timer uses the same capped frame deltas as edge scrolling. Changing target or zone, losing acceptance or leaving the tree resets the timer. Scrolling takes priority. Cancellation leaves already expanded branches open and discards the pending move.

### Table rows

A keyed generator can return an [MTableRowBase](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MTableRow.cpp) for custom painting or an [MTableRow](../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) for the shared table row style. Both take one child through `SetContent`. Keep the row as the direct list child. Existing generators can still return plain widgets.

- Override `InitializeRow` to read the published owner, ID and index. Sorting a surviving row updates the index without initializing it again. A pending refresh temporarily revokes lookups. When the list releases a bound row, `ResetRow` runs after detachment and before recycling. Clear per-item subscriptions there. The owner reference is weak.
- Use `IsItemSelected`, `IsItemSelectable` and `HasSelectorFocus` for presentation. The `TableRow` style provides even and odd backgrounds, hover, active and inactive selection, and a separate selector marker. Selection is active while the list contains focus. The marker requires list focus and can remain visible on a deselected item. Row brushes paint before content.
- Supply an optional second span of nonselectable IDs to `FMonaListItemsSource::Create`. Each must occur once in that span and exist in the order. These rows still render and their children can handle input. Navigation, range selection and select-all skip them even outside the viewport. Direct selection and batches reject excluded IDs. Publish a new snapshot to change eligibility and prune selection.
- A child that handles the press keeps its own gesture. Otherwise a selectable table row captures the pointer and requests list focus. Pressing an already selected single-toggle item or pressing within a multi-selection without modifiers defers deselection or collapse until release over that row. Moving five logical units triggers `OnDragDetected` once and cancels the deferred action. Capture loss, rebinding, snapshot replacement and intervening selection changes also cancel it. Return a drag operation from the hook to transfer the gesture to the root. Returning null keeps row capture through release.

### Header and multi-column rows

Use [MHeaderRow and MMultiColumnTableRow](../../../Engine/Source/Runtime/Mona/Public/Widgets/MHeaderRow.h) with a keyed list. Default-constructed multi-column rows resolve the pinned header from their enclosing `MTableView`. For a custom layout, pass the header explicitly to the row and arrange the header and body with equal available width on the same surface. Rows consume the current column snapshot during layout.

- `MHeaderRow::Create` and `SetColumns` require unique, nonempty `FName` IDs and valid widths and cell padding. The vector determines display order. Invalid replacements leave the old snapshot intact. Use `SetColumnVisible` to toggle a column and `SetColumnWidth` to change a width or weight.
- Fixed and manual columns reserve logical units. Manual columns expose a six-unit resize grip, which also sets their minimum width. Capture loss rolls back an in-progress resize unless an external change superseded the preview. Fill columns share the remaining width by positive weight. The header and rows use the same horizontal box rules. Cell padding and alignment apply inside the reserved width.
- Derive a row and implement `GenerateWidgetForColumn(columnId, itemId)`. Return a detached widget or null for an empty slot. Read a mounted cell with `GetWidgetForColumn`. Resizing and reordering preserve surviving cell widgets and focus. Hiding or removing a column releases its cells. Showing it generates new ones. Recycling a row clears the previous item's cells before binding the next ID. Value-only changes can update an existing cell directly.
- Give a sortable column an `InitialSort` direction and pass an `OnSort` callback to the header. A click or keyboard activation requests that initial direction or the opposite of the current direction. The model decides whether to accept. On acceptance, publish the ordered snapshot with `RefreshItems` and the single sort indicator with `SetSort`. Sorting uses stable IDs and preserves selection. A callback that references the owning view should capture it weakly.

### Table row drop zones

Implement `OnCanAcceptDrop` and `OnAcceptDrop` on a [table row](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MTableRow.cpp). The first callback receives the drag event, proposed `EMonaItemDropZone` and current stable ID. Inspect the typed payload and return the proposed zone, a replacement zone or `std::nullopt` to reject. Keep this query free of model edits. Drop eligibility is independent of selection. Rejected drags can bubble to an ancestor.

For a vertical row, the top and bottom bands each use one quarter of the full arranged height, clamped to 3–10 logical units. The upper band proposes `AboveItem`, the lower band proposes `BelowItem` and the middle including the boundaries proposes `OntoItem`. Clipping restricts the hit without moving the boundaries. On release the row repeats the query with the current binding and position. Only `OnAcceptDrop` commits the model edit. Return true if the edit succeeded. Publish flat list order through `RefreshItems` and tree snapshots through `RefreshTree`.

`GetItemDropZone()` reports feedback only for the active handler. The `TableRow` style supplies `DropAbove` and `DropBelow` insertion brushes with thickness from their logical height, and a full-row `DropOnto` brush. The root paints feedback above content and below the pointer preview. Custom rows can override `OnPaintDragOver`.

An accepting row scrolls its list while the pointer stays near the visible top or bottom. Each edge band spans one quarter of the clipped viewport up to 24 logical units. Speed increases linearly to ten rows per second. `Update()` uses elapsed monotonic time during a drag. Hosts and tests can supply seconds with `Update(deltaSeconds)`. The root caps a step at 100 ms and rechecks the hit and feedback after layout and row recycling, including frames without pointer motion.

### Brushes and static images

[FMonaBrush](../../../Engine/Source/Runtime/Mona/Public/Styling/MonaBrush.h) describes no drawing, a solid fill, a stretched image or a sliced box. MImage uses the logical size of the selected UV region for measurement. Replacing the pixels at the same size only repaints. Frame brushes use their allotted bounds. Slot padding controls content placement independently of slice margins.

Use FMonaImageData::Create with tightly packed top-down RGBA8 UNORM rows and straight alpha. Creation checks the byte count and copies the input. Packed tint is `0xAABBGGRR`. The surface shader multiplies sampled channels by the corresponding normalized tint, including alpha. An absent optional image can reserve space with a positive logical size and emits no geometry. Transparent brushes also skip drawing.

[Box expansion](../../../Engine/Source/Runtime/Mona/Private/Styling/MonaBrush.cpp) computes shared edges once per axis. Margins are fractions of the selected source. Opposing margins may sum to one. Corners preserve logical size until they need to shrink proportionally. Collapsed destination strips disappear. Each remaining quad carries the original clip and the same immutable pixel reference.

A published box can reference one viewport, text layout or static image. No source denotes a solid. [Packet preparation](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurface.cpp) skips conflicting sources before requesting a viewport. Adjacent static quads batch by image identity and scissor. Each [surface renderer](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurfaceRenderer.cpp) uploads a resident image once and evicts unused entries on its next draw. Queued packets own pixels independently of the widget tree. Resolved batches hold texture references through submission.

## Native surfaces

[FMonaApplication](../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) creates dedicated retained windows with `AddNativeWindow`. An external host can use `AddSurfaceWindow` with its own packet consumer. The application owns the surface and its root mounts the window. An existing immediate or direct scene target cannot be adopted. Registration precedes swapchain creation. Close cancels input and drops unsubmitted data before viewport retirement.

On Windows, pass the initial client size of a retained window in logical units. Position stays in desktop coordinates. [GLFW](../../../Engine/Source/Runtime/ApplicationCore/Private/Window/GlfwWindow.cpp) scales the initial size and follows monitor DPI changes. The Windows bridge scales the current client size before adding the destination frame. Existing host windows keep their platform sizing policy. After creation, window size queries and explicit native resizes still use platform client units.

The native root divides Windows client pixels by the window DPI scale for layout and pointer input. On macOS, client coordinates already use points and the input scale stays at one. Before dispatch, preparation and submission, the surface checks for geometry changes. A DPI change cancels a captured edit and invalidates any packet prepared for the previous scale. Text metrics, padding, scroll offsets and drag steps stay in logical units.

The [packet builder](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurface.cpp) applies framebuffer-to-logical ratios independently on each axis. Clip edges are clamped and rounded to the nearest pixel before computing extents. UV origin is top left. The vertex stream uses normalized RGBA bytes with straight alpha. The shader multiplies sampled color by the tint. Texture and target formats govern sRGB conversion. Only adjacent quads with identical scissor, texture, text mask and receipt share a batch.

Before scene submission, resolve weak image sources from the retained paint list, including clean frames. Request the full arranged physical size for each visible image. Empty clips, absent textures and expired sources create no scene demand. The private renderer holds strong texture references in the queued packet and rotates vertex buffers per window across in-flight frames. After scene submission, consume each packet once. Reject stale dimensions. Only an advanced presentation serial acknowledges a consumed generation on that viewport.

Dedicated surfaces own keyboard and pointer input. Forward physical releases to game state and keep immediate handling on other windows. GLFW owns ordinary button capture. Unexpected Win32 capture loss cancels a still-captured gesture. Host focus loss, minimization and destruction also cancel interaction. The adapter routes left-button gestures, wheel events and keyboard input.

The `Mona.Surface` program is registered for Game and Editor. The authored host supplies shader preparation. Cooked hosts load the registered program directly from the shader library. Non-Shipping Launch accepts `DURIN_MONA_SAMPLE=1` for a companion window or `verify` for an additional native-only startup probe. Neither is enabled by default.

## Game viewport overlay

The [game layer host](../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp)
mounts the local controller's optional tree in its own root. It follows the
main viewport, scene generation, native window, world and local controller.
The host reads the current pawn each frame and sends a value to the layer.
A clean root reuses its paint list. The [game window](../Rendering/Pipeline/ViewportRendering.md#game-window-path)
still needs a packet on each scene draw.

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
only a pause taken by this host. Queued packets own no gameplay objects.

## Typed styles and surface themes

[FMonaStyles](../../../Engine/Source/Runtime/Mona/Public/Styling/MonaStyle.h) provides a complete built-in palette. A button combines a padded label and frame. Checkboxes and combos compose button styles with independent indicator and arrow extents. A combo owns the option role for its popup. Numeric fields compose an editable field with a range brush. Frame state selection follows effective enablement, press and hover. Keyboard focus is painted separately.

To derive a theme, copy the parent set's `Values`, change typed fields and call `FMonaStyleSet::Create`. Publication validates each role and replaces an invalid role with its built-in value. Missing required image data counts as invalid. Use the no-draw brush to intentionally suppress a state. `FallbackRoles` reports each rejected role once per published set. `GetResources()` enumerates unique immutable image references. The resulting set retains no parent or global registry.

```cpp
FMonaStyles Styles;
Styles.Button.Frame.Background = FMonaBrush::Solid(0xff695128);
Styles.Combo.Option.Label.Padding = 12;
Root.SetStyleSet(FMonaStyleSet::Create(std::move(Styles)));
```

Select a set on an independent FMonaWidgetRoot or call `FMonaApplication::SetSurfaceStyleSet` for a registered window. Pass null to restore the built-in set. The root coalesces requests until the next layout or publication boundary. Theme changes reach the content and live popup outside input dispatch and traversal. Mounted rows inherit the current set. Detaching restores defaults for inherited roles before reuse. MonaCore only carries the opaque set and change notification. Custom `OnStyleChanged` implementations may update presentation values and existing slots. Keep child structure and model state unchanged.

Omitting a control style inherits its role. Passing a value or calling `SetStyle` pins the entire role, even when equal to the current inherited value. `ClearStyle` resumes inheritance. `SetFrameStyle` and `ClearFrameStyle` override and restore just the frame. Generated captions use the parent control's label values. Custom child content retains its own bindings.

Use `&FMonaStyles::Heading` or `&FMonaStyles::Caption` when constructing a label, or select a compatible member with `SetStyleRole`. For example, a button can select `&FMonaStyles::Primary`. A local override stays in effect until cleared. [Mona Settings](../../../Engine/Source/Runtime/Launch/Private/MonaSettings.cpp) overrides preview size and opacity locally. [Sandbox](../../../Sandbox/Source/Runtime/Sandbox/Private/SandboxGameLayer.cpp) supplies its set through IGameLayer::StyleSet at bind time. The game host releases the set at detach.

[Check indicators and arrows](../../../Engine/Source/Runtime/Mona/Private/Styling/MonaStyle.cpp) use two shared in-memory images each. The slot reserves the maximum normal and alternate extents and centers the current image. Checked or open state changes only paint. Effective disablement replaces the icon tint. Option highlight and selection belong to the option style.

For left markers and the caret, brush size X sets width. For underlines and the numeric range bar, size Y sets height. Set the applicable dimension when supplying a solid marker. Change only `Tint` to preserve its geometry. Caret width participates in draft measurement and horizontal scrolling. Changing selection, caret or validation colors leaves the local undo stack intact.

Equal effective styles preserve the snapshot. Color and same-size art changes repaint. Padding and icon extents remeasure. Family, size, atlas mode, scale or text changes reshape the affected run. A draft preserves its layout and caret stops across unrelated remeasurement.

### Headless theme checks

The [control tests](../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) use `DURIN_MONA_CONTROLS` as a fresh output filename. On Windows the theme probe appends `.theme.csv` to that filename. Modes 0, 1, 2 and 4 measure clean updates, palette changes, button padding and heading font size respectively. The probe times selection through publication with prebuilt sets. It compares retained text layouts and prepares CPU packets separately. The eviction test substitutes fake textures and keeps one old packet alive across host teardown.

## Common controls

[Common controls](../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) use UTF-8 captions. On Windows, [FMonaFontServices](../../../Engine/Source/Runtime/Mona/Private/Fonts/MonaFontServices.cpp) starts with the Mona application on its UI thread before RHI initialization. It requests a single-threaded COM apartment compatible with file dialogs and respects a host's existing apartment. It retains DirectWrite, WIC and single-threaded Direct2D factories and renders a temporary default-font character during loading. Shutdown closes windows first, releases factories on the same thread, then balances successful COM initialization. A standalone root outside that lifetime uses scoped resources.

MBorder paints behind one child. MButton::Create places caption padding on the slot. Use a shared MButton and SetContent to supply a custom subtree. Pointer events bubble from the deepest hit to the button unless handled earlier.

MNumericDrag::Create builds a horizontal box with Auto caption and units and a Fill value. Supply unpadded strings in FMonaNumber. The field switches between its label and editor and exposes one Tab stop. The editor requests focus after the tree edits take effect. Enter and Escape return focus to the field. Tab leaves focus on the next control. Each label passes its own UTF-8 run to DirectWrite for shaping, measurement and system font fallback. Install Chinese fonts for Chinese text. Each label retains its current immutable layout, bounded to 4096 by 1024 logical pixels. The font service has no caption, digit-column or complete-string cache.

Use MScrollBox as a constrained vertical stack with direct rows. Wheel events bubble at the scroll limit. Tab and Shift+Tab traverse non-collapsed focusable widgets in tree order and reveal the focused descendant. MButton, MCheckBox and MComboBox share MPressable activation on release inside the visible clip or a fresh Enter or Space press. MCheckBox::Create accepts a caption or detached content. MComboBox::Create arranges a caption, value and arrow in separate slots. Apply owner values through SetChecked and SetSelection. A request can be rejected without changing the displayed value. MNumericDrag supports the original bounded integer API and an FMonaNumber format with optional bounds, fractional step, display precision, caption and units. GetNumber and SetNumber preserve the underlying double independently of formatting. A numeric handler returns the accepted model value. Rejecting a proposal with an empty result ends the gesture and releases capture. The [Level Editor pilot](../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) supplies its own property adapter. Drag four logical units per step or press Left or Right. The first change emits Begin and Preview. An edited gesture ends with Commit or Cancel. Returning to the original value, Escape and ownership loss restore the original value. Click without dragging or press Enter to select the full editable number. A changed, valid draft uses Begin, PreviewText and one terminal event. SetNumber silently replaces a stale draft when the source changes.

[MTextEntry](../../../Engine/Source/Runtime/Mona/Private/Widgets/MEditableText.cpp) provides the single-line draft for MEditableText and the numeric field's editor. The draft owns UTF-8 selection, local undo and redo, horizontal scroll and validation. DirectWrite supplies cluster positions before raster scaling, including whitespace. The fallback navigates scalar boundaries with estimated advances. FMonaStyle supplies focus, selection, error and disabled colors. Enter accepts once or leaves the rejected draft editable. Ordinary focus transfer accepts valid input and discards invalid input. Escape and forced cancellation discard the draft. Read-only text ignores edits.

MComboBox keeps focus while its temporary MScrollBox is open. The root hosts one popup separately from content measurement, arranges it after the anchor and tests it first. Mona chooses the side with room and limits the menu to the surface. Opening creates one row per option. Scrolling arranges the visible range. Moving the highlight never publishes a choice. Escape, an outside press, loss of focus, clipping out the anchor or removing it dismisses the menu. The outside press is consumed.

In a non-Shipping Windows build, set `DURIN_MONA_SAMPLE=controls` to open **Mona Settings**. Launch owns the [settings tree](../../../Engine/Source/Runtime/Launch/Private/MonaSettings.cpp). The in-memory tests compile that same builder independently of the native host. A vertical splitter separates the scrolling form from its preview. A two-column grid keeps captions and numeric controls aligned. Drag the divider, adjust size and opacity, cancel a numeric drag, reset, then shrink the window to check scrolling and focus reveal. The preview is local to this sample. Its window follows approved host destruction and can be closed independently.

### Glyph atlas

During the Mona application lifetime the [Windows glyph atlas](../../../Engine/Source/Runtime/Mona/Private/Fonts/WindowsGlyphAtlas.h) handles horizontal left-to-right bitmap glyphs. Its DirectWrite callback keys grayscale coverage by resolved font face, glyph index, pixel size and fractional origin.

The label measures at its logical font size. When the root scale changes, the label regenerates coverage at the new pixel size. For example, size 16 uses 24 pixels at 150% and 32 pixels at 200%. Logical row heights, padding and hit bounds stay unchanged. A label whose scaled raster would exceed 4096 × 1024 pixels keeps logical-resolution coverage and scales it during drawing.

The font service selects an atlas by the physical em size passed to DirectWrite. Sizes through 72 pixels use the regular atlas. Larger sizes use a second atlas so a burst of large glyphs can roll over independently. This threshold selects a cache and does not affect glyph eligibility. Each atlas allocates a 512 × 512 R8 page (256 KiB) on its first ink slot and packs cropped glyphs with transparent borders. Direct2D still rasterizes to BGRA. Mona reads only the alpha byte for glyphs and whole lines. The [surface shader](../../../Engine/Shaders/Slang/MonaSurface.slang) uses the red channel as text coverage and multiplies it by the foreground alpha. Ordinary images keep their RGBA samples. Each layout stores local glyph bounds and page UVs. Windows on the same UI thread share both atlases. New glyphs only fill unused slots. Published glyph rectangles and their transparent borders never change. Layouts and queued draws keep old pages alive across atlas resets. Closing a window releases its layouts, and font shutdown drops both active pages.

When sampling the atlas directly, each surface uploads the full page once and tracks its own revision and last packing row. When new glyphs arrive, it uploads from that row through the latest occupied row, including any rows missed between submissions. The page mutex protects these whole-row reads against simultaneous writes until the RHI has copied the bytes. Composing a line only reads published rectangles.

[Surface preparation](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurface.cpp) emits glyph quads directly for opaque text when one raster pixel maps to one destination pixel. At high DPI, Mona rounds the run origin once and preserves the fractional advances used to rasterize each glyph. At 100%, fractional origins retain subpixel filtering. For translucent tint, a fractional 100% origin or a mismatch between raster scale and target scale, Mona composes a temporary R8 mask before filtering or tinting. Whole-line fallback remains independent of this choice. Consecutive quads sharing a clip and texture can batch together. Each surface keeps the textures from its latest submission. After the draws, the shared shader binding returns to the white texture so it cannot retain a closed window's last image. Submitted GPU work can still hold images until completion.

When an existing page fills up, Mona discards the partial glyph list and replays the same DirectWrite layout once on a fresh page. The old page remains readable by earlier layouts and packets. A layout that fills an initially empty page goes straight to whole-line rasterization. Each layout therefore uses only one texture.

DirectWrite recommends a rendering mode for each resolved face at the actual raster size. Outline runs use whole-line rendering because separate draws can change antialiasing. For bitmap runs Mona scales the glyph's design bounds to pixels, centers the ink in a 128 × 128 tile with room for a clear border and checks the rasterized edges before packing. Oversized or clipped glyphs, standalone roots, unsupported runs and failed glyph draws use Direct2D whole-line rasterization. An unsupported run leaves the active atlas available to other layouts. Set `FMonaTextStyle::bUseGlyphAtlas` to false for this reference path. The Windows UI thread clears and reuses one 256 × 64 software target for masks that fit. Larger masks and standalone roots use temporary exact-size targets. Non-Windows text providers and editable text remain outside this implementation.

## Input and cancellation

Send physical pointer coordinates to `Dispatch`. Widgets receive logical coordinates. A captured pointer continues outside bounds. Key commands carry modifiers and repeat state. Committed Unicode scalars arrive separately at focus. SetFocus, navigation and pointer replies share a transition. The new path becomes current before the old target receives FocusLost. Pending removals can suppress FocusReceived. Events bubble through weak parents until handled. Structural edits during dispatch are queued and validated when applied. A queued request can become invalid before it runs.

SetEnabled controls local eligibility. IsEffectivelyEnabled includes ancestors. Disabled content still measures, paints and occludes. Pick returns the geometric hit. Dispatch trims the disabled branch before bubbling, so enabled ancestors can still scroll. Removing eligibility clears affected interaction owners and closes anchored menus. Re-enabling never restores an edit. Read-only text and locked property rows retain their own policies.

HasFocus identifies the leaf, HasFocusWithin includes its ancestors and HasCapture identifies the pointer owner. The root records focus cause and versions deferred notifications. Both pointer and keyboard focus use a visible marker. Frame colors prioritize disabled, pressed, hovered and normal states. Selection and tentative highlight have separate visuals. Text tint changes reuse the existing layout.

Each root remembers the last physical pointer position and a weak hover leaf. Direct hover notifications cover changed branches only. Capture restricts hover to the common part of the geometric and capture paths. The root updates stationary hover after arrangement without dispatching a synthetic move. PointerLeave clears hover while keeping capture. LoseCapture cancels only the captured gesture, preserving keyboard focus. Host deactivation uses CancelInteraction.

Replies request focus, capture or release. A normal pointer up releases capture silently. Detachment, collapse, host cancellation and root teardown clear affected owners before notifying them. Call `CancelInteraction` on host focus loss. A widget owning both devices can receive both loss notifications and must terminate its gesture once. The control decides whether Escape cancels. Editor adapters own transaction history.

### Drag and drop

The [root drag router](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaDragDrop.cpp) owns one primary-pointer gesture within a surface. It uses logical coordinates, the current clipped hit path and the existing dispatch queue. The [headless tests](../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) exercise source recycling, nested targets, cancellation and reentrant teardown.

1. Handle `Down` with `{.bHandled = true, .bDetectDrag = true}`. This requests capture. Once a move reaches five logical units from the press, the root sends the captor one internal `EMonaInput::DragDetected`. Hosts cannot inject this event. Return `{.bHandled = true, .DragDrop = Operation}` to begin. Table rows expose the same decision through `OnDragDetected`.
2. Derive a payload type from `FMonaDragDropOperation` and create an instance for each gesture. Copy stable IDs and any required model context before returning it. The operation owns the gesture after capture loss. The source may be detached or reused immediately. Revalidate the IDs against the destination model at drop time.
3. During a drag, normal hover and keyboard navigation pause. `OnDragLeave` and `OnDragEnter` run on the changed portions of the hit path. Read the typed payload using `Event.GetOperationAs<T>()`. `OnDragOver` bubbles from the eligible leaf until a handler returns true. The operation receives that result in `OnDragged`. Its optional `OnPaint` can append a clipped preview above content and popups without adding a hit target.
4. On release the root resolves the live path and clears the active operation before invoking target `OnDrop`. A handler returning true accepts the drop and stops bubbling. Hover feedback does not commit a drop. The root balances remaining leave notifications and calls the operation's `OnDrop` exactly once with `Accepted`, `Rejected` or `Cancelled`.

`PointerLeave` clears the drag path and hides the preview while preserving the operation for re-entry. Escape, semantic Back, `CancelDragDrop`, host capture loss, interaction cancellation and root content replacement cancel an active drag without dropping. Target removal withdraws that branch only. Use `IsDragDropping()` to distinguish an active operation from ordinary widget capture. Native file transfer and cross-window routing are outside this contract.

### Focus and navigation

The root resolves a temporary path from the focused leaf to its content. A target must support keyboard focus and remain attached through enabled, noncollapsed ancestors. Offscreen widgets can receive direct or sequential focus. Popup content is a separate pointer tree. The combo anchor retains keyboard focus. A queued RequestFocus is weak and revoked on subtree cancellation, including detach followed by immediate reuse.

[Navigation](../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaNavigation.cpp) gives controls first use of raw key events. A handled key-down or semantic action can request a direction in FMonaReply. Otherwise only an unhandled key-down falls back to Tab, Shift+Tab or plain arrows. Control, Alt and Super combinations remain available to shortcuts. Key-up and Character never trigger fallback. GetAction maps unmodified Enter and Space to Accept and Escape to Back. Controls own activation, repeat, editing and cancellation. Capture or a focus redirect prevents another movement for that key. Hosts can call Navigate directly for a direction.

FMonaInput identifies Keyboard, Pointer, Gamepad or Direct origin. Raw key and pointer events infer the source when constructed. Use EMonaInput::Action with an explicit source and Accept or Back for device commands. Leave Key at None. Actions follow the focus path and never update pointer hover. Text and number editors use IsSubmit and IsCancel to keep Space available for text. Accepted semantic text commits report EMonaTextCommit::Accept separately from Enter and FocusTransfer.

Navigate defaults to Direct. The source follows a navigation request through OnNavigation and the resulting focus notifications. FocusCause describes how focus changed independently of the originating device. A separate programmatic focus request starts a new transfer.

OnNavigation is a read-only query from the leaf upward. Escape continues the search for a boundary. Stop confines movement to the subtree and consumes a failed search. Wrap also retries from the opposite edge. WrapSequential confines both arrow axes and Tab to a cyclic child order. Up and Left use Previous, Down and Right use Next. Explicit names a weak destination subject to the same eligibility checks as SetFocus. A modal host should focus inside its subtree and set a boundary there. A painted shade alone cannot define a navigation scope.

Tab follows child order and wraps at the surface. Reverse Tab walks the same order backwards. Arrows scan the current arrangement within the boundary. Candidates need positive perpendicular overlap and a facing edge beyond or touching the source edge. The nearest edge wins, followed by greater overlap and then reverse paint order. An arrow miss at the surface is unhandled. The search uses clipped logical rectangles.

Up and Down search inside the nearest vertical scroll owner first. After a spatial miss the owner can continue to an unarranged focus stop in tree order. At the edge of a fixed-height list, navigation requests one adjacent index in the current data generation. The root reveals its projected row bounds, settles layout and searches the realized row from the leading or trailing end. Tab only visits mounted rows. A new data generation, owner loss, cancellation and a competing focus transfer revoke this navigation request. A one-row viewport can recycle the source during this operation. The destination always comes from the requested index after layout.

Direct and navigation focus reveal the target once. The root uses the current weak focus and transfer version. It projects the clipped branch from the nearest arranged ancestor. During OnArrangeChildren, a non-null Arrange.Query identifies a single measured child. Return its bounds through Arrange without publishing geometry, consuming pending scroll commands or modifying interactive state. The scroll box projects a missing row from cached extents, the grid aligns just the requested cell and the splitter uses temporary tracks. An unarranged inner viewport must enter layout before it can scroll. Each owner passes the translated target to the next outer viewport. The retry budget allows two attempts per scroll owner and stops on unchanged offsets. A visible target stays put. An oversized target aligns at the top. MScrollBox accepts optional reveal padding in logical units, capped at half the spare height. Pointer focus and subsequent wheel movement do not schedule a reveal. Editable text keeps its own caret scroll.

# Mona Control Navigation Plan

Summary: Route keyboard and menu navigation through validated focus paths, separate sequential and spatial movement, and reveal focused descendants in retained Mona surfaces.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Stages 0–5 passed the headless gates. [Focus and navigation](../../../Runtime/Application/MonaWidgets.md#focus-and-navigation) and the [Sandbox pilot](../../../Runtime/Gameplay/SandboxGameplay.md#standalone-mona-pilot) own the runtime contracts. Physical keyboard and controller feel, native focus handoff, mixed-DPI visuals and screen-edge scrolling remain manual follow-ups.

### Stage 5 evidence

Compared UE 5.8 NavigationConfig key and action rules with SlateApplication routing OnKeyDown and OnNavigation. The [game host](../../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp) now sends original keyboard events and calls Navigate for focus entry, recovery and controller traversal. The [Sandbox boundary](../../../../Sandbox/Source/Runtime/Sandbox/Private/SandboxGameLayer.cpp) requests cyclic sequential movement on both axes. F10, repeat, pause and input restoration stay with the host. The current pad API produces menu actions without device-specific widget keys. Confirm and Back use Enter and Escape through the same control dispatch. Device-aware prompts or per-device semantics would need input-source metadata.

Win64 Debug on 2026-12-23 passed 117 distinct headless tests on the Stage 5 changes over `ac90419af`. DevTool ran MonaCoreBoundaryTests (28), MonaViewportTests `FMonaControls.*:FMonaSurfaceTests.*` (64), ViewportTests `FDetailsPanelTargetingTests.*:FLevelEditorContextSelectionTests.*:FWorldOutliner*SelectionTests.*:FTransformProxyTests.*` (22) and SandboxGameplayTests `FSandboxGameLayerTests.*` (3). The final assertion-only changes reran the mixed Details case and all three fake client cases. Launch, Sandbox and EditorGridVulkanTests compiled. Engine and Sandbox source and test inventories found no other host key consumers. The new rule adds an enum value without changing widget layout or virtual dispatch. Stage 4 covered the broad ABI build. No native windows, editor, game or GPU tests ran.

The settings builder retained its grid, scrolling and splitter. Details navigation, resizing, theme changes, cancellation and invalid Tab transfer left model and history unchanged. A valid numeric Tab committed one history entry. Text selection, local undo, numeric steps, combo highlight, popup cancellation and activation remained control-owned. Fake clients exercised every arrow, reverse Tab, a focusable sibling outside the menu, editing, popup Back, key releases, focus loss, pause restoration, reopening and controller reconnect.

#### CPU measurements

Raw samples under `Build/MonaP4/V1/` use prefixes `Nav5Close` and `Nav5Repeat`. Set DURIN_MONA_CONTROLS to a fresh absolute path ending in `UI.csv` and DURIN_MONA_ROWS to one ending in `Rows.csv` for the selections above. The repeat restricted execution to NavigationBoundsSearchAndReusesVisibleText, SettingsAndGridReuseTextAcrossGeometryChanges, PopupAndTypingReuseCleanSnapshots and CompareCameraRowBuilds. Each cell lists three runs of median/p95/maximum in µs, with nearest-rank p95. Each arm used 180 warmups then 600 samples at scale 1. For the four-row CSV discard frames below 180 per arm. Other tables already exclude warmups. The fresh combo fixture warms application fonts and creates a new control per sample.

| Workload | Initial runs | Isolated repeat |
| --- | --- | --- |
| Navigation idle | 0.1/0.6/13.8 · 0.1/0.8/4.7 · 0.1/0.8/4.2 | 0.1/0.2/3.1 · 0.1/0.4/1.6 · 0.1/0.4/3.9 |
| Tab | 22.1/35.1/1493 · 24.2/42.8/2111.6 · 24.4/38.3/190.7 | 12.5/24.2/99.3 · 12.5/25/165.3 · 13.4/26.2/147.7 |
| Up and Down | 29.55/53.7/5327.9 · 29.05/45/737.3 · 29.25/55.2/884.9 | 16.3/33.1/184.8 · 17.2/33.9/90.9 · 18.1/36.7/104.2 |
| Retained reveal | 48.4/114.6/29626.7 · 47.55/101.3/8992.2 · 47.8/73.4/2552.5 | 25.3/48.5/145.4 · 32.35/77.1/458.2 · 26.15/62.9/143.7 |
| Virtual recycle | 132.65/307/3964.2 · 111.25/333.6/10168.2 · 123.05/284.2/5607 | 50.8/123.9/314.4 · 74/212.5/490.5 · 59.35/173.2/399.9 |
| Settings idle | 0.2/1/228.7 · 0.2/1.5/2662.4 · 0.2/1/1220.2 | 0.2/0.8/21 · 0.2/0.8/3.5 · 0.2/0.8/20.1 |
| Settings resize | 34.1/76.4/5749.7 · 34.45/75.3/8188.6 · 32.7/63.6/2878.3 | 26.55/46.9/281.2 · 20.5/41.3/125.2 · 18.5/31.7/100.9 |
| Splitter drag | 44.9/112/45181.9 · 42.4/113.7/5512.5 · 44.5/115/4857.2 | 33.05/69.6/318.2 · 25.4/50.6/169.9 · 26.6/51.2/178.1 |
| Box reference | 12.9/20.6/192.5 · 12/18.3/224.1 · 12.6/21.4/151.7 | 7.9/13.6/58.5 · 7.6/13.5/83.2 · 7.5/15.6/139.1 |
| Grid | 11.8/24.7/40956.7 · 12.2/22.5/478.1 · 11.8/20/7589.5 | 9.9/18.9/81.6 · 8/15.6/70.3 · 7.1/14.6/64.5 |
| Four-row retained idle | 1.7/2.1/16.9 · 1.7/1.9/51.3 · 1.4/2/22 | 0.7/0.8/83.4 · 0.8/0.8/8.3 · 1.7/1.7/44.6 |
| Direct drag | 178.95/362.8/3535.7 · 185.35/356/1588.4 · 185.9/471.8/2700.2 | 78.95/219.1/388.1 · 84.7/226.9/461.4 · 84.3/214.4/458.7 |
| Retained drag | 216.6/451.7/1961.7 · 220.25/452.6/1258.9 · 199.35/477.8/3016.6 | 84.65/264.5/575.6 · 95.15/269.1/578.2 · 81.9/234.2/542.5 |
| Paired drag delta | 31.95/269.4/1750.3 · 27.25/269.8/946.5 · 12.6/295.4/2841.2 | 6.3/180.1/500.9 · 5.25/149.8/508.4 · 2.1/146.6/422.5 |
| First expansion | 143.85/316.1/969 · 143.65/289.5/3117.8 · 149.35/393.5/13704.3 | 67/191.4/332.3 · 62.45/164.9/1918 · 62.15/162.8/284.8 |
| Typing | 55.9/126.8/872.2 · 57.6/112.6/503.5 · 59.55/138.8/2964.8 | 27.55/69.4/217.8 · 26.5/67.4/248.7 · 26.55/64.4/169.3 |
| Reopening | 128.65/280.6/1006.1 · 128.05/265.7/1718.1 · 134.5/336.3/4071 | 58.85/173.1/303.1 · 54.05/153.7/319.9 · 53.9/163.5/447.6 |

The unchanged layout fixture kept zero idle work, one arrangement per geometry change and zero text replacements. Grid minus equivalent boxes had paired medians of −1.2, −0.1, −0.7 µs initially and 0.95, −0.15, −0.5 µs on repeat. Box median spread was 0.9 and 0.4 µs. The initial 45.18 ms splitter peak and 29.63 ms reveal peak did not recur. Their cause is unknown.

Navigation measured dispatch through snapshot publication on ten visible 40-unit labels. Row focus queries include validation visits. Idle, Tab, arrows, reveal and recycling made 0, 5, 13, 15 and 14 queries respectively. Their root measure/arrange counts were 0/0, 0/0, 0/0, 0/1 and 1/2. Every unchanged visible layout survived, ten on stationary paths and nine on scrolling paths. The 10,000-item list created ten rows and rebound one per edge move. Only Tab and arrows alternated the same two destinations. Arrow minus Tab paired medians were 7.3, 5.2, 5 and 3.7, 4.5, 4.8 µs against Tab spreads of 2.3 and 0.9 µs. Reveal and recycle are separate absolute workloads.

Both series met the 100 µs retained idle, 300 µs paired ordinary edit and 5 ms first expansion median budgets. Direct drag median spread was 6.95 and 5.75 µs. Each drag arm wrote the same values once per move and finished with one undoable transaction. No matched complex edit was available, so the 500 µs complex delta remains unverified. Cold startup was outside this headless run.

### Stage 4 evidence

Compared local UE 5.8 SScrollBox::ScrollDescendantIntoView and OnNavigation with SListView::RequestNavigateToItem. Mona retains its synchronous layout loop. A versioned weak focus drives bounded reveal. The list supplies projected row bounds and resolves an index after recycling. The root validates the owner, focus and capture before resolving a destination. No host-specific controls or secondary focus state are required.

Two differences matter for future work. Mona only retains geometry for visible entries, so a clipped path may need a targeted replay of panel arrangement. Consider a read-only child geometry query if Stage 5 measurements show significant repeat visits. Lists have fixed heights and no persistent item keys across refresh. Reordering invalidates a pending request even at the same item count. Stable identity would belong to a future list data-source contract.

The [headless fixtures](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) cover a tall grid, nested clipping, oversized rows, clamped padding, visible and hidden targets, wheel scrolling, first and last items, failed generation, cancellation, disabling a live source, redirect, refresh and reattachment. In the 10,000-item case a 40-unit viewport created two 20-unit rows. One Down across the edge reused one row in two layout passes. Ten idle updates added zero passes or binds. The nested grid settled within four passes. A single-row viewport can recycle the source before resolving its replacement.

Win64 Debug on 2026-12-23 passed 98 headless cases on the Stage 4 changes over `40b58e2a0`. DevTool ran MonaCoreBoundaryTests (28), MonaViewportTests `FMonaControls.*` (59), ViewportTests `FDetailsPanelTargetingTests.Retained*:FDetailsPanelTargetingTests.MixedControls*:FDetailsPanelTargetingTests.Reflected*` (8) and SandboxGameplayTests `FSandboxGameLayerTests.*` (3). The full build covered Launch and Sandbox. EditorGridVulkanTests compiled. No native window, editor, game or GPU test was launched.

### Stages 1–3 evidence

[FMonaWidgetRoot](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) resolves temporary focus paths and revokes queued weak requests on subtree loss. [MonaNavigation](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaNavigation.cpp) separates raw input, semantic requests and boundary resolution. Tab follows the logical tree without collecting every stop. Arrow keys scan arranged entries. Compared with Slate's hit grid, Mona uses positive overlap on effective clips and exact touching edges in logical space. Greater overlap and then topmost paint order resolve ties. A modal boundary confines search even if a background button would otherwise win.

A regression in the intermediate NavCheckedUI run blocked Tab after list recycling cleared focus. The corrected guard preserves a redirect during layout while allowing traversal to start when no target remains. The original list assertion and a separate hover redirect fixture cover both cases.

Win64 Debug on 2026-12-23 passed 145 distinct headless cases under `Build/MonaP4/V1/NavFinal*`. MonaCoreBoundaryTests (28) covered transfers, cancellation, reattachment, key precedence, shortcuts and boundaries. Focused MonaViewportTests (59) covered grids, spans, Z order, modals, split handles, partially clipped rows, capture, scale changes, text, numeric controls and combos. Focused ViewportTests (55) and SandboxGameplayTests (3) covered Details, selection, transforms and fake game hosts. The shared widget and reply changes passed the full Engine and Sandbox build and EditorGridVulkanTests compilation. No native windows, editor, game or GPU tests ran.

### Stage 0 findings

Compared local UE 5.8 source under `Engine/Source/Runtime/` with the current Engine and Sandbox tree. This plan follows Slate responsibilities with one keyboard focus per Mona surface.

| Slate evidence | Mona finding and decision |
| --- | --- |
| `Slate/Private/Framework/Application/SlateUser.cpp` uses WeakFocusPath. `SlateCore/Private/Layout/WidgetPath.cpp` resolves weak paths and handles interruptions. `SlateApplication.cpp` in the same application directory versions SetUserFocus and notifies the old and new paths. | [The root](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) already tracks weak focus, cause, FocusVersion and pending edits. Resolve a short-lived root-to-leaf path from existing weak parents. Keep one authority for focus. Preserve the [current transfer contract](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation). |
| `Slate/Private/Framework/Application/NavigationConfig.cpp` maps directions separately from Accept and Back. SlateApplication routes preview down the path and key events up. `SlateCore/Private/Widgets/SWidget.cpp` returns a navigation request from default OnKeyDown. | Dispatch currently collects all Tab stops before the focused control sees the key. Give controls first use of ordinary keys, then apply shared navigation defaults to unhandled key-downs. Reserve preview interception for demonstrated host needs. Preserve raw characters, modifiers and repeat. |
| SlateApplication processes OnNavigation from leaf to boundary. Its destination search calls ToNextFocusedPath for Next and Previous, and FindNextFocusableWidget for arrows. `SlateCore/Private/Input/HittestGrid.cpp` checks the directional sweep, nearest edge, ancestry, enabled state and focus support. | Keep Tab in logical child order. Use the root's existing arranged entries and clips for directional search. Start with a linear scan per request. No second spatial index or per-frame focus list. |
| `Slate/Private/Widgets/Layout/SScrollBox.cpp` handles axis navigation, OnFocusChanging and deferred ScrollDescendantIntoView. `Slate/Private/Widgets/Views/STableViewBase.cpp` can defer ScrollIntoView until rows exist. | [MScrollBox](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp) has row ends, RevealRow and RevealChild for a direct child. A grid taller than the viewport can obscure the actual focused descendant. First bring the direct row into layout, then refine by descendant geometry. [MListView](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MWidget.cpp) recycles rows and needs a stable item request before resolving a widget. |
| Slate navigation rules distinguish leaving a boundary, stopping, wrapping and explicit destinations. Action mapping also supports gamepad input. | [GameSurface](../../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp) rewrites all menu arrows to Tab and synthesizes Tab for initial focus and gamepad movement. Move the single-column policy to the menu boundary. [Native input](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) already carries key and character events separately. Keep focus loss, pause, capture restoration and device polling with hosts. |

## Goal

A keyboard user can traverse a form, move across a grid, reach a clipped control and return from a popup without losing edits or moving focus twice. Opening a game menu isolates it from gameplay. Each request ends with one validated destination, an explicit stop or an unhandled result.

MonaCore owns path resolution, event routing, generic navigation requests, boundary rules and geometry search. Mona controls own editing, activation, popup behavior and scroll policy. Hosts choose initial focus, permitted shortcuts and modal behavior. Keep the existing tree, focus transition, deferred edit queue, layout invalidation and transaction owners. Preserve application defaults.

Defer multiple simultaneous users, analog stick tuning, platform accessibility integration, IME redesign, animated scrolling, docking and a general shortcut framework. No dependency on the legacy property editor. No per-control type switches in the root.

## Implementation Stages

### Stage 0: Compare Slate navigation and settle ownership

- [x] Trace focus, key routing, sequential and directional search, scroll reveal and menu integration. Identify existing behavior to retain, differences to test and headless gates.

### Stage 1: Resolve focus paths and guard transfers

- [x] Characterize direct, pointer, navigation and cancellation causes in [MonaCoreBoundaryTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp). Cover same-target requests, nested focus, cross-root rejection, capture independent of focus, and focus changes requested during loss callbacks.
- [x] Factor one path resolver over [MWidget](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) and FMonaWidgetRoot. Verify root membership, parent continuity, enabled and noncollapsed ancestors, and leaf eligibility. A mounted target may be offscreen. Keep paths transient and avoid retaining detached subtrees or geometry across edits. Treat the popup as a separate tree with an explicit anchor relationship.
- [x] Share the resolver between SetFocus, reply-driven focus and keyboard dispatch. Preserve publication of the new focus before ordinary loss. Revalidate after queued edits and before receipt or reveal. Suppress stale requests on redirect, removal, disablement, collapse, recycling, root replacement and teardown. Clear cancelled ownership before callbacks. Verify exactly one loss and at most one matching receipt, including a widget that also owns capture.

### Stage 2: Separate keyboard actions from sequential navigation

- [x] Add small typed direction and action mappings alongside [input and replies](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h). Reuse dispatch for keyboard and semantic host requests. Bubble raw keys along the resolved path. Resolve a navigation reply or unhandled default once, after edits and source revalidation. A handled edit, a changed source or active pointer capture must prevent fallback movement. Key-up and Character never trigger traversal.
- [x] Replace the pre-dispatch Tab collection with a path-based sibling and descendant walk. Preserve insertion order across overlay Z changes and grid spans. Skip disabled or collapsed branches. Keep a numeric composite to one logical stop. Test initial Tab and Shift+Tab, both ends, an empty root, a sole stop, reverse order, and Ctrl, Alt or platform command combinations reserved for shortcuts.
- [x] Define navigation boundary replies for Escape to parent, Stop, Wrap and a validated explicit destination. Escape here means leaving a search scope, distinct from the Escape key. Default sequential traversal wraps within the surface. Stop consumes the request. Reject foreign, dead or ineligible explicit targets. Never traverse another root. Keep an anchored combo's tentative highlight separate from keyboard focus and close it on the existing transfer path.

### Stage 3: Search arranged geometry for directional focus

- [x] Resolve Left, Right, Up and Down against current logical geometry after pending layout. Restrict candidates to eligible descendants of the active boundary with a nonempty effective clip. Exclude self, unrelated popup layers and covered modal content. Use a directional strip overlapping the source on the perpendicular axis, compare facing edges, then perpendicular overlap and stable traversal order for ties. Document any difference from Slate's default sweep with fixtures.
- [x] Apply the nearest boundary rule before escaping outward. Default arrows stop moving at the surface edge without wrapping. An explicit wrap searches from the opposite edge once. Keep no-target behavior deterministic and let an unhandled request reach the host. A scroll owner can resolve a clipped neighbor in Stage 4. Never substitute global Tab order for a failed spatial search.
- [x] Use [MonaViewportTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) for asymmetric grids, spans, nested boxes, Z ties, split panes, partial clips, resizes, disabled ancestors and nonfocusable handles. Verify all four directions at scales 1, 1.25, 1.5 and 2. Repeat after changing layout between key presses. Verify clean navigation needs no measure pass.

### Stage 4: Reveal descendants and navigate virtual rows

- [x] Carry a weak target and focus version through the existing reveal and post-layout work. Use the scroll owner's row cache to expose an unarranged branch. Refine from the actual descendant rect inside the viewport with minimal scroll and clamped padding. Resolve nested scroll owners inside out once geometry exists. Define leading-edge alignment for an oversized target and no movement for an already visible target. Preserve pointer placement and user wheel scrolling.
- [x] Allow the scroll owner to continue movement along its axis beyond the visible edge. In a virtual list request an index within the current data generation, realize only the required viewport, then resolve the intended focusable descendant. Keep Tab limited to realized rows. Drop pending work on RefreshItems, cancellation, changed focus or detach. Never follow a recycled pointer into a different item.
- [x] Bound retries by nesting depth and layout progress. Stop on unchanged offsets, missing items or stale requests. Test a tall grid row, nested clips, first and last items, a failed generator and 10,000 rows. Record realization, rebinding and pass counts. Repeated idle updates must perform no further work. Keep [editable text](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MEditableText.cpp) caret scrolling independent of outer reveal.

### Stage 5: Integrate hosts and close headless acceptance

- [x] Audit [controls](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp), the [settings tree](../../../../Engine/Source/Runtime/Launch/Private/MonaSettings.cpp) and [Details](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp). Preserve caret and selection arrows, local undo, numeric steps, combo highlight, Enter and Space activation, Escape cancellation and repeat policy. Test Tab commit, rejected input and cancellation separately. A search, reveal, resize or theme change alone must produce zero property writes or history entries. A successful edit commits once.
- [x] Send real keyboard events through the menu. Use the same semantic navigation entry for initial focus and gamepad commands. Keep the Sandbox menu's current previous and next behavior for both arrow axes, wrapping and reverse Tab through a local boundary policy. Give the active editor or popup first refusal of Back before host dismissal. Keep F10, device repeat, pause ownership and restoration in the host. Cover [fake clients](../../../../Sandbox/Tests/Native/Private/SandboxGameplayTests.cpp), focus loss, reconnect, modal isolation and reopening.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Inventory shared symbols across Engine and Sandbox. Run MonaCoreBoundaryTests and focused headless MonaViewportTests, ViewportTests and SandboxGameplayTests with in-memory roots, synthetic input, fake clients and CPU packets. Validate Launch and Sandbox. Compile affected GPU tests only. Use a full build for broad shared widget ABI changes. Launch no native window, editor or game.
- [x] Compare the unchanged [layout fixtures](MonaControlLayout.md#stage-5-evidence) and [first-version criteria](MonaControlComposition.md#first-version-performance-criteria) on the same host and preset. Separate idle, Tab, directional moves, scroll reveal and recycling. Use three runs with 180 warmups and 600 measured requests per arm. Record median, p95, maxima, reference spread, candidate visits, layout passes, realized rows and text reuse. Pair only equivalent routes and edits. Report new unmatched paths separately. Repeat noisy results and retain peaks. Require zero clean layout work, bounded search and realization, and no reshaping of unchanged visible text at constant scale.
- [x] Update widget and host contracts, record exact coverage and close on headless gates. Leave physical keyboard and controller feel, native focus handoff, mixed-DPI focus visuals and screen-edge scrolling for later manual review.

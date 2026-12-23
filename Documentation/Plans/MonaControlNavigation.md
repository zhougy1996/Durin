# Mona Control Navigation Plan

Summary: Route keyboard and menu navigation through validated focus paths, separate sequential and spatial movement, and reveal focused descendants in retained Mona surfaces.

Last reviewed: 2026-12-23

Status: Active
Completed:

## Current Status

Stages 0–3 are complete. Begin Stage 4 with nested scroll reveal, then add navigation by item index across virtual row boundaries. [Focus and navigation](../Runtime/Application/MonaWidgets.md#focus-and-navigation) documents current semantics. Game menu mapping and final performance acceptance remain in Stage 5.

### Stages 1–3 evidence

[FMonaWidgetRoot](../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) resolves temporary focus paths and revokes queued weak requests on subtree loss. [MonaNavigation](../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaNavigation.cpp) separates raw input, semantic requests and boundary resolution. Tab follows the logical tree without collecting every stop. Arrow keys scan arranged entries. Compared with Slate's hit grid, Mona uses positive overlap on effective clips and exact touching edges in logical space. Greater overlap and then topmost paint order resolve ties. A modal boundary confines search even if a background button would otherwise win.

A regression in the intermediate NavCheckedUI run blocked Tab after list recycling cleared focus. The corrected guard preserves a redirect during layout while allowing traversal to start when no target remains. The original list assertion and a separate hover redirect fixture cover both cases.

Win64 Debug on 2026-12-23 passed 145 distinct headless cases under `Build/MonaP4/V1/NavFinal*`. MonaCoreBoundaryTests (28) covered transfers, cancellation, reattachment, key precedence, shortcuts and boundaries. Focused MonaViewportTests (59) covered grids, spans, Z order, modals, split handles, partially clipped rows, capture, scale changes, text, numeric controls and combos. Focused ViewportTests (55) and SandboxGameplayTests (3) covered Details, selection, transforms and fake game hosts. The shared widget and reply changes passed the full Engine and Sandbox build and EditorGridVulkanTests compilation. No native windows, editor, game or GPU tests ran.

### Stage 0 findings

Compared local UE 5.8 source under `Engine/Source/Runtime/` with the current Engine and Sandbox tree. This plan follows Slate responsibilities with one keyboard focus per Mona surface.

| Slate evidence | Mona finding and decision |
| --- | --- |
| `Slate/Private/Framework/Application/SlateUser.cpp` uses WeakFocusPath. `SlateCore/Private/Layout/WidgetPath.cpp` resolves weak paths and handles interruptions. `SlateApplication.cpp` in the same application directory versions SetUserFocus and notifies the old and new paths. | [The root](../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) already tracks weak focus, cause, FocusVersion and pending edits. Resolve a short-lived root-to-leaf path from existing weak parents. Keep one authority for focus. Preserve the [current transfer contract](../Runtime/Application/MonaWidgets.md#input-and-cancellation). |
| `Slate/Private/Framework/Application/NavigationConfig.cpp` maps directions separately from Accept and Back. SlateApplication routes preview down the path and key events up. `SlateCore/Private/Widgets/SWidget.cpp` returns a navigation request from default OnKeyDown. | Dispatch currently collects all Tab stops before the focused control sees the key. Give controls first use of ordinary keys, then apply shared navigation defaults to unhandled key-downs. Reserve preview interception for demonstrated host needs. Preserve raw characters, modifiers and repeat. |
| SlateApplication processes OnNavigation from leaf to boundary. Its destination search calls ToNextFocusedPath for Next and Previous, and FindNextFocusableWidget for arrows. `SlateCore/Private/Input/HittestGrid.cpp` checks the directional sweep, nearest edge, ancestry, enabled state and focus support. | Keep Tab in logical child order. Use the root's existing arranged entries and clips for directional search. Start with a linear scan per request. No second spatial index or per-frame focus list. |
| `Slate/Private/Widgets/Layout/SScrollBox.cpp` handles axis navigation, OnFocusChanging and deferred ScrollDescendantIntoView. `Slate/Private/Widgets/Views/STableViewBase.cpp` can defer ScrollIntoView until rows exist. | [MScrollBox](../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp) has row ends, RevealRow and RevealChild for a direct child. A grid taller than the viewport can obscure the actual focused descendant. First bring the direct row into layout, then refine by descendant geometry. [MListView](../../Engine/Source/Runtime/MonaCore/Private/Widgets/MWidget.cpp) recycles rows and needs a stable item request before resolving a widget. |
| Slate navigation rules distinguish leaving a boundary, stopping, wrapping and explicit destinations. Action mapping also supports gamepad input. | [GameSurface](../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp) rewrites all menu arrows to Tab and synthesizes Tab for initial focus and gamepad movement. Move the single-column policy to the menu boundary. [Native input](../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) already carries key and character events separately. Keep focus loss, pause, capture restoration and device polling with hosts. |

## Goal

A keyboard user can traverse a form, move across a grid, reach a clipped control and return from a popup without losing edits or moving focus twice. Opening a game menu isolates it from gameplay. Each request ends with one validated destination, an explicit stop or an unhandled result.

MonaCore owns path resolution, event routing, generic navigation requests, boundary rules and geometry search. Mona controls own editing, activation, popup behavior and scroll policy. Hosts choose initial focus, permitted shortcuts and modal behavior. Keep the existing tree, focus transition, deferred edit queue, layout invalidation and transaction owners. Preserve application defaults.

Defer multiple simultaneous users, analog stick tuning, platform accessibility integration, IME redesign, animated scrolling, docking and a general shortcut framework. No dependency on the legacy property editor. No per-control type switches in the root.

## Implementation Stages

### Stage 0: Compare Slate navigation and settle ownership

- [x] Trace focus, key routing, sequential and directional search, scroll reveal and menu integration. Identify existing behavior to retain, differences to test and headless gates.

### Stage 1: Resolve focus paths and guard transfers

- [x] Characterize direct, pointer, navigation and cancellation causes in [MonaCoreBoundaryTests](../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp). Cover same-target requests, nested focus, cross-root rejection, capture independent of focus, and focus changes requested during loss callbacks.
- [x] Factor one path resolver over [MWidget](../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) and FMonaWidgetRoot. Verify root membership, parent continuity, enabled and noncollapsed ancestors, and leaf eligibility. A mounted target may be offscreen. Keep paths transient and avoid retaining detached subtrees or geometry across edits. Treat the popup as a separate tree with an explicit anchor relationship.
- [x] Share the resolver between SetFocus, reply-driven focus and keyboard dispatch. Preserve publication of the new focus before ordinary loss. Revalidate after queued edits and before receipt or reveal. Suppress stale requests on redirect, removal, disablement, collapse, recycling, root replacement and teardown. Clear cancelled ownership before callbacks. Verify exactly one loss and at most one matching receipt, including a widget that also owns capture.

### Stage 2: Separate keyboard actions from sequential navigation

- [x] Add small typed direction and action mappings alongside [input and replies](../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h). Reuse dispatch for keyboard and semantic host requests. Bubble raw keys along the resolved path. Resolve a navigation reply or unhandled default once, after edits and source revalidation. A handled edit, a changed source or active pointer capture must prevent fallback movement. Key-up and Character never trigger traversal.
- [x] Replace the pre-dispatch Tab collection with a path-based sibling and descendant walk. Preserve insertion order across overlay Z changes and grid spans. Skip disabled or collapsed branches. Keep a numeric composite to one logical stop. Test initial Tab and Shift+Tab, both ends, an empty root, a sole stop, reverse order, and Ctrl, Alt or platform command combinations reserved for shortcuts.
- [x] Define navigation boundary replies for Escape to parent, Stop, Wrap and a validated explicit destination. Escape here means leaving a search scope, distinct from the Escape key. Default sequential traversal wraps within the surface. Stop consumes the request. Reject foreign, dead or ineligible explicit targets. Never traverse another root. Keep an anchored combo's tentative highlight separate from keyboard focus and close it on the existing transfer path.

### Stage 3: Search arranged geometry for directional focus

- [x] Resolve Left, Right, Up and Down against current logical geometry after pending layout. Restrict candidates to eligible descendants of the active boundary with a nonempty effective clip. Exclude self, unrelated popup layers and covered modal content. Use a directional strip overlapping the source on the perpendicular axis, compare facing edges, then perpendicular overlap and stable traversal order for ties. Document any difference from Slate's default sweep with fixtures.
- [x] Apply the nearest boundary rule before escaping outward. Default arrows stop moving at the surface edge without wrapping. An explicit wrap searches from the opposite edge once. Keep no-target behavior deterministic and let an unhandled request reach the host. A scroll owner can resolve a clipped neighbor in Stage 4. Never substitute global Tab order for a failed spatial search.
- [x] Use [MonaViewportTests](../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) for asymmetric grids, spans, nested boxes, Z ties, split panes, partial clips, resizes, disabled ancestors and nonfocusable handles. Verify all four directions at scales 1, 1.25, 1.5 and 2. Repeat after changing layout between key presses. Verify clean navigation needs no measure pass.

### Stage 4: Reveal descendants and navigate virtual rows

- [ ] Carry a weak target and focus version through the existing reveal and post-layout work. Use the scroll owner's row cache to expose an unarranged branch. Refine from the actual descendant rect inside the viewport with minimal scroll and clamped padding. Resolve nested scroll owners inside out once geometry exists. Define leading-edge alignment for an oversized target and no movement for an already visible target. Preserve pointer placement and user wheel scrolling.
- [ ] Allow the scroll owner to continue movement along its axis beyond the visible edge. In a virtual list request an index within the current data generation, realize only the required viewport, then resolve the intended focusable descendant. Keep Tab limited to realized rows. Drop pending work on RefreshItems, cancellation, changed focus or detach. Never follow a recycled pointer into a different item.
- [ ] Bound retries by nesting depth and layout progress. Stop on unchanged offsets, missing items or stale requests. Test a tall grid row, nested clips, first and last items, a failed generator and 10,000 rows. Record realization, rebinding and pass counts. Repeated idle updates must perform no further work. Keep [editable text](../../Engine/Source/Runtime/Mona/Private/Widgets/MEditableText.cpp) caret scrolling independent of outer reveal.

### Stage 5: Integrate hosts and close headless acceptance

- [ ] Audit [controls](../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp), the [settings tree](../../Engine/Source/Runtime/Launch/Private/MonaSettings.cpp) and [Details](../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp). Preserve caret and selection arrows, local undo, numeric steps, combo highlight, Enter and Space activation, Escape cancellation and repeat policy. Test Tab commit, rejected input and cancellation separately. A search, reveal, resize or theme change alone must produce zero property writes or history entries. A successful edit commits once.
- [ ] Send real keyboard events through the menu. Use the same semantic navigation entry for initial focus and gamepad commands. Keep the Sandbox menu's current previous and next behavior for both arrow axes, wrapping and reverse Tab through a local boundary policy. Give the active editor or popup first refusal of Back before host dismissal. Keep F10, device repeat, pause ownership and restoration in the host. Cover [fake clients](../../Sandbox/Tests/Native/Private/SandboxGameplayTests.cpp), focus loss, reconnect, modal isolation and reopening.
- [ ] Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Inventory shared symbols across Engine and Sandbox. Run MonaCoreBoundaryTests and focused headless MonaViewportTests, ViewportTests and SandboxGameplayTests with in-memory roots, synthetic input, fake clients and CPU packets. Validate Launch and Sandbox. Compile affected GPU tests only. Use a full build for broad shared widget ABI changes. Launch no native window, editor or game.
- [ ] Compare the unchanged [layout fixtures](Archive/2026-12/MonaControlLayout.md#stage-5-evidence) and [first-version criteria](Archive/2026-12/MonaControlComposition.md#first-version-performance-criteria) on the same host and preset. Separate idle, Tab, directional moves, scroll reveal and recycling. Use three runs with 180 warmups and 600 measured requests per arm. Record median, p95, maxima, reference spread, candidate visits, layout passes, realized rows and text reuse. Pair only equivalent routes and edits. Report new unmatched paths separately. Repeat noisy results and retain peaks. Require zero clean layout work, bounded search and realization, and no reshaping of unchanged visible text at constant scale.
- [ ] Update widget and host contracts, record exact coverage and close on headless gates. Leave physical keyboard and controller feel, native focus handoff, mixed-DPI focus visuals and screen-edge scrolling for later manual review.

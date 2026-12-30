# Mona Docking Architecture Plan

Summary: Align Mona with Slate's global and local tab managers, role-based docking, movable tool tabs and native window drag lifecycle.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stages 0 through 5 complete. Stage 6 is active. The primary owns the menu
and Level toolbar. Floating wells now support whole-area return. The macOS single-display
checks and architecture review passed. Finish Windows, physical display
changes and live editor interactions against the
[shipped workspace](../Editor/Architecture/Framework/WorkspaceFramework.md#shared-placement-and-recovery)
before archival.

## Goal

Keep the main Level editor anchored. Let users reorder, stack, split, tear off
and redock eligible tabs across native windows. A Content Browser can join
Details, float on another display and return to a global tab well without
losing its state. Private Level panels stay with Level. Restarts preserve one
owner per instance, including after interrupted saves.

## Slate reference and selected boundaries

Use these UE 5.8.4 symbols under `Engine/Source` as behavioral references.

| Reference | Decision for Durin |
| --- | --- |
| `Runtime/Slate/Private/Framework/Docking/TabManager.cpp`, `FGlobalTabmanager::NewTabManager`, `SetMainTab` | One global manager per application session. Associate each child manager with its owning Major tab. Protect the designated main tab individually. |
| `Editor/LevelEditor/Private/LevelEditor.cpp`, `ETabRole::MajorTab` and `NewTabManager` | Host the Level workspace inside a Major tab. Level owns its own layout and local spawners. |
| `Runtime/Slate/Private/Framework/Docking/FDockingDragOperation.cpp`, `CanDockInNode`, `OnDragged` | Evaluate the role, destination, ancestry and drop method together. Use a cursor-following preview during transit. |
| `Editor/ContentBrowser/Private/ContentBrowserSingleton.cpp`, `RegisterNomadTabSpawner`, `DockContentBrowserDrawer` | Register globally and resolve the active Major's child manager when docking. UE can summon another browser and copy settings. Preserve browser state and one live owner per tab key across presentation changes. Widget identity is an implementation choice. |

### Ownership

- **MonaCore** owns value identities, layout structure and pure placement
  rules. Separate registered type, stable instance ID and containing layout.
  Moving a Nomad preserves its key. Resolve roles from trusted registrations.
  A file cannot grant permissions. Keep widgets, native handles and storage out.
- **Mona** owns the manager hierarchy, global registration lookup, live
  ownership, drag routing and atomic transfer. Extend `FTabManager` and reuse
  `MDockingArea`, its splitter tree and tab wells. Each manager owns one
  embedded primary area and its floating areas. The global manager tracks
  owners through weak associations. Use one source for live instance lookup.
- **MainFrame** composes the root, window decoration, edit guards, focus and
  workspace storage. **LevelEditor** supplies its profile, local factories
  and toolkit policy. **ContentBrowser** supplies browser content and state.
  Keep editor identities and file migration out of Mona.
- Leave asset document identity, save prompts and close admission with
  toolkits. Existing document strips, Console and Activity windows need no
  conversion. Defer multiple browser instances and new asset editor hosts.

### Placement rules

| Role | Allowed destinations | Constraints |
| --- | --- | --- |
| Major | Original global manager's tab wells or empty areas, including tear-off | No edge splits. The main Level tab cannot move or close. |
| Panel | Owning manager's stacks, splits and floating areas | Reject foreign managers. Preserve required and standalone close policies. |
| Document | Owning manager only when explicitly hosted as a dock tab | Preserve toolkit admission. Visual tab styling grants no permissions. |
| Nomad | Any compatible tab well in this hierarchy, local splits and new floating areas | No global edge split. A new float stays with the current manager unless explicitly transferred. |

Reject cycles, foreign sessions, stale instances, invalid geometry and moves
that empty a required primary area. A required panel must survive layout
changes but need not be immovable. Validate restore against legal resulting
structure, independent of gesture-only restrictions. Temporary manager-wide
suspension remains available during incompatible operations.

## Implementation Stages

### Stage 0: Revise docking contracts before implementation

Prerequisite for every source change. Record the approved replacements as
transition rules with explicit current and target behavior. Keep implemented
contract text accurate until each replacement ships.

- [x] Reconcile [Mona layout and drag contracts](../Runtime/Application/MonaWidgets.md#dock-layout-values)
  with the placement table. Narrow the common-manager requirement to local
  roles. Replace universal profile-scope equality with local ownership or
  registered global eligibility. Distinguish preview windows from committed
  native children. Preserve source capture, desktop-only gesture tear-off,
  deferred publication, edit veto, rollback and destination revalidation.
- [x] Reconcile [workspace profiles](../Editor/Architecture/Framework/WorkspaceFramework.md#retained-dock-profiles)
  and [browser lifetime](../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime).
  Replace the mandatory Host split and Host-only browser persistence with
  active-owner placement. Define drawer, background tab, foreground tab and
  floating focus behavior. Keep Ctrl+Space reveal, Window toggle, explicit
  reset scopes, browser veto and single-session state.
- [x] Inventory API consumers across every project in `Durin.dworkspace`.
  Map `FKey`, `FProfile`, `bAllowTabDrag`, `bDocumentTabs`, provider tokens,
  layout readers, direct commands and tests to the rules they enforce.
  Coordinate browser actions with [UX Polish](Archive/2026-12/MonaEditorUXPolish.md) and
  [UI Refinement](MonaEditorUIRefinement.md). Keep visual work there.
- [x] Freeze legacy fixtures and expected outcomes for valid, hidden,
  corrupt and compact layouts. Record which tests retain safety guarantees
  and which express superseded restrictions. Review the resulting contract
  diff and migration mapping in a separate commit before Stage 1.

Exit when every restriction has an owner, replacement and acceptance case.
Do not enable Host-wide dragging or bypass scope validation as an interim fix.

#### Consumer and regression inventory

Searched `Engine/{Source,Tests}` and `Sandbox/{Source,Tests}` from
`Durin.dworkspace` for docking headers, qualified keys and profiles, manager
and spawner types, flags, storage paths and command call sites. All direct
consumers found are in Engine. Repeat the search when changing public APIs.

| Current consumer | Replacement and acceptance |
| --- | --- |
| MonaCore `DockLayout` and Mona `TabManager` | Replace unconditional scope equality in `PrepareRestore` and `FindOpenablePanel`. Allow a registered Nomad with a stable key, reject an identically named foreign local and a duplicate hidden claim. |
| Mona `MDockingArea`, `MTabButton`, `MTabWell` and DurinEd `DocumentTabWell` | Replace manager equality in `ResolveDrop` and whole-profile drag admission with the placement table. Changing `bDocumentTabs` must change no permissions. Recheck direct move, split and float against the same pinned root and cycle cases. |
| Mona `FDockSpawners`, DurinEd `RetainedWorkspace` and LevelEditor `FLevelEditorToolkit::PanelContent`, `LevelDockProfile` | Keep token withdrawal, weak caches and local factory lifetime. Revoke during creation and before deferred commit. A replacement registration cannot inherit an old operation. |
| MainFrame `DockSettings`, `WorkspaceShell`, `WorkspaceBars`, `MainFrameModule` | Replace Host `bAllowTabDrag = false`, fixed `PlaceNode` and selected-only lookup. Check Window toggle, Ctrl+Space, Float Panel, reveal, both resets and the migration cases below. Verify toolbar and search focus after redock. |
| ContentBrowser controller and retained view | Keep the single session across the [location matrix](../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime). UX Polish retains activation and operation checks. UI Refinement owns drawer header, overflow and visual baselines. |

Preserve these existing checks as implementation gates.

- `MonaViewportTests` / `DockLayoutTests.cpp` covers order, unique body
  claims, rejected edits, save publication, seeded moves and tree repair.
- `MonaCoreBoundaryTests` / `MonaRetainedTests.cpp` covers release hit testing,
  decorator cleanup and cancellation. Add native drag evidence separately.
- `EditorShellTests` / `DockProfileTests.cpp` retains provider withdrawal,
  small-host restoration, monitor removal, rejected-file protection and
  retry. Keep `BrowserSplitRestoresIndependently` as schema-1 import evidence.
  Replace its production Host split expectation with one shared owner after
  restart and independent logical resets. No other surveyed test requires
  removing a safety assertion.
- `EditorShellDesktopTests` / `NativeFloatRestoreAndRedockShareWindowOwnership`
  retains native parent, unavailable display, detach veto, movable required
  Viewport and standalone close coverage.

#### Legacy migration cases

Freeze these legacy inputs for the Stage 3 fixture reader. Each line is
one complete whitespace-delimited file in `DockSettings.cpp` grammar.
Use the first line as `Level.dock` and one subsequent line as
`HostBrowser.dock`, in order A through E. Use a 1600 × 1000 logical client
unless specified. The writer stores panel and instance only. Recover scope
from the validated header before translating the known Host browser key.

```text
MonaDock 1 LevelEditor 1 0 1 Horizontal 0.76 Stack 1 "Viewport" "" "Viewport" "" Vertical 0.35 Stack 1 "Outliner" "" "Outliner" "" Stack 1 "Details" "" "Details" ""
MonaDock 1 Host 1 0 1 Vertical 0.6 Stack 1 "LevelEditor" "" "LevelEditor" "" Stack 1 "Content Browser" "" "Content Browser" ""
MonaDock 1 Host 1 1 "Content Browser" "" 1 Stack 1 "LevelEditor" "" "LevelEditor" ""
MonaDock 1 Host 1 0 1 Stack 2 "LevelEditor" "" "LevelEditor" "" "Content Browser" ""
MonaDock 1 Host 1 0 1 Stack 1 "LevelEditor" ""
MonaDock 2 Host 1 0 1 Stack 1 "LevelEditor" "" "LevelEditor" ""
```

| Input | Required result |
| --- | --- |
| A, visible split | Anchor Level globally. Wrap the unchanged local tree above Browser at first share 0.6. Browser has one global identity and one local placement. |
| B, hidden | No live browser tab. Reveal opens the drawer. Docking consumes hidden intent without a second claim. |
| C, background | Keep the global well order and Level selected. Reveal selects Browser. Window toggle can close it while in the background. |
| D truncated or E future schema | Keep source bytes, load safe Host defaults and retain valid Level in memory. Block combined saves until explicit reset backs up rejected bytes. Backup failure leaves protection in force. |
| A at 20 × 10 | Preserve both existing Level splits. Append Browser to the Viewport stack without disturbing its selection. Do not create an undersized split. Later resizing cannot rewrite intent. |

Repeat with the Side display removed using `RoundTripAndMonitorRemoval`.
Preserve the local floating tree and clamp its normal bounds. After successful
save, restart with stale legacy inputs still present. The new snapshot wins.
A failed replacement must leave the previous complete generation readable.

### Stage 1: Separate identity and placement policy in MonaCore

Depends on Stage 0. Use the [consumer inventory](#consumer-and-regression-inventory) and [placement rules](#placement-rules). Start in [DockLayout](../../Engine/Source/Runtime/MonaCore/Public/Docking/DockLayout.h).

- [x] Model local and global registrations, instance identity, role and
  designated main tab. Keep required presence, default floating preference
  and presentation independent. Migrate callers without changing saved keys
  in place.
- [x] Give preview, commands and drop commit one placement decision using
  value inputs from Mona. Share structural checks with layout loading.
  Preserve limits, duplicate rejection and unavailable-provider pruning.
- [x] Verify the role table through public operations, including a pinned
  root, movable required Viewport, invalid global split, spoofed scope,
  self-descendant target and the last primary tab.

Exit when direct operations cannot bypass the policy and existing local
layouts still round-trip. Keep foreign transfers disabled until Stage 3.

#### Stage 1 evidence

- Rechecked UE 5.8.4 `FDockingDragOperation::CanDockInNode` and the main
  tab vetoes. Searched Engine and Sandbox source and test roots again.
  Scope-sensitive menu and provider consumers are in MainFrame.
- Tested `71ad27d25` plus the Stage 1 source and test diff on macOS arm64,
  `MacOS-arm64-Debug-DurinEditor`. All 10 `MonaViewportTests` cases matching
  `DockLayout.*` passed, as did `MonaCoreBoundaryTests` and `EditorShellTests`.
  Coverage includes same-name local and global registrations, spoofed scope,
  duplicate hidden claims, ancestor attachment, pinned and required tabs,
  primary occupancy, split depth and legacy profile round trips.
- Full `MonaViewportTests` passed 148/149. The unrelated
  `FMonaSurfaceTests.RoutesOnlyToOwnerAndDropsStaleAndClosedFrames` expected
  one double press and observed zero at `ViewportDisplaySourceTests.cpp:5842`.
  Reproduced that failure alone on unchanged `71ad27d25` and verified the
  restored patch byte for byte before final validation. No input workaround.
  Reports under `Build/` include `DockingCases.xml`, `DockingStage1.xml`
  and `DockingBaseline/click.xml`. The default preset excludes application
  tests. Native window and platform qualification remain open for Stage 6.

### Stage 2: Establish global and child tab manager ownership

Depends on Stage 1. Replace sibling wiring in
[WorkspaceShell](../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceShell.cpp).

- [x] Bind the global manager to the root window and Level's child to its
  Major tab. Derive a floating parent from the live host. Support owner
  relocation, activation and child shutdown before owner destruction.
- [x] Resolve local factories and shared Nomad registrations through the
  hierarchy. Reuse provider revocation and weak caching. Make invocation
  find an existing instance before spawning, even in a background stack.
- [x] Verify reentrant creation, registration withdrawal, stale deferred
  actions, teardown with open floats and independent local IDs in two child
  managers. Use a fixture for the second Major.

Exit when the shell can locate the active child and foreground an existing
tool in its actual window without keeping parallel ownership state.

#### Stage 2 evidence

- Compared UE 5.8.4 `FGlobalTabmanager::NewTabManager`,
  `GetTabManagerForMajorTab`, `OnTabRelocated` and `OnTabClosing`.
  Mona can reparent existing windows in its own window tree. The session
  retains the child until removal, with weak links back to the session.
  Moved the existing weak factory registry from DurinEd to Mona. Searched
  Engine and Sandbox source and test roots. Only Engine had direct consumers.
- Tested `3e58846e1` plus the Stage 2 source and test diff on macOS arm64
  Debug DurinEditor. `EditorShellTests` and its `FDockProfileTests.*` filter
  passed. Two Majors with identical local keys retained independent content.
  Shared-tool activation selected its original background stack. Duplicate
  restore, recursive creation, token replacement and revocation during
  publication preserved ownership. See `Build/Dock2Profiles.xml`.
- `MonaViewportTests` passed all 10 `DockLayout.*` cases. The full target
  passed 148/149 with the same Stage 1 double-press failure at
  `ViewportDisplaySourceTests.cpp:5842`. See `Build/Dock2Layout.xml` and
  `Build/Dock2.xml`. No changes to pointer input.
- Sandbox discovery returned LaunchServices -10827. Both
  `EditorShellDesktopTests` cases matching `FDockProfileTests.*` passed
  in the authorized macOS desktop session, including relocation, redock
  and teardown with a child float. Stage 6 reused the local report path.
  Restored `DURIN_ENABLE_APPLICATION_TESTS=OFF`. Windows and mixed-DPI qualification
  remain in Stage 6.

### Stage 3: Make cross-manager transfer and persistence recoverable

Depends on Stage 2. Extend the existing slot transfer in
[MDockingArea](../../Engine/Source/Runtime/Mona/Private/Docking/MDockingArea.cpp)
and [TabManager](../../Engine/Source/Runtime/Mona/Private/Docking/TabManager.cpp).

- [x] Prepare both layouts and any hidden native child before detachment.
  Validate both hosts, provider lifetime, target and edit guards again
  before publication. Transfer ownership once, then notify, save and retire
  empty areas. On failure restore bodies, selection, order, focus and
  pending save intent. Publish no provisional window or foreground event.
- [x] Persist related Host and Level snapshots together in a versioned
  workspace file via atomic replacement. Coalesce saves across transfers,
  retry failed writes and flush on shutdown. Keep independent logical reset
  boundaries and unrelated asset-editor files. Restore registrations before
  resolving placements. Reject duplicate live or hidden claims.
- [x] Implement and test migration on fixtures only until Stage 5.
  Import `HostBrowser.dock` and `Level.dock` only when the new file is
  absent. Preserve Level splits, floats and selection. Translate a visible
  Host split into a split around the Level root using its share when it fits.
  Preserve a background browser as a background tab and a closed one as
  available to the drawer. Fall back to a legal stack at compact size.
  Keep legacy originals until successful publication. Protect corrupt input
  from overwrite until explicit reset with rejected-file preservation.
- [x] Inject veto, failed attachment, destroyed target and interrupted write.
  Restart after success, failure, reset and repeated migration. Verify one
  owner, no leaked native child and either complete old or complete new state.

Exit when a test Nomad moves in both directions and survives restart without
duplicate spawning, partial snapshots or changes to unrelated layouts.

#### Stage 3 evidence

- Compared UE 5.8.4 `FTabManager::OnTabRelocated`,
  `FGlobalTabmanager::OnTabRelocated` and `SaveAllVisualState`. Mona
  retires obsolete claims on publication and saves both related layouts
  through the root timer. MainFrame owns the file format and import policy.
- Tested `f162a4989` plus the Stage 3 diff on macOS arm64 Debug DurinEditor.
  `EditorShellTests` passed, including round trips in both directions,
  late veto with focus recovery, target loss, failed attachment, duplicate
  claims, interrupted replacement and retry. Migration covered background
  and hidden tabs, compact stacking, display removal and rejected backups.
  See `Build/Dock3.xml`.
- All 10 `DockLayout.*` cases passed in `Build/Dock3Layout.xml`.
  Full `MonaViewportTests` passed 148/149 with the previously reproduced
  double-press failure at `ViewportDisplaySourceTests.cpp:5842`.
- All three authorized desktop `FDockProfileTests.*` passed, including
  rollback of a provisional native window and return of the same live
  widget. See `Build/Dock3Native.xml`. Restored
  `DURIN_ENABLE_APPLICATION_TESTS=OFF`. Windows and mixed-DPI checks
  remain in Stage 6.

### Stage 4: Unify tab dragging and native window tear-off

Depends on Stage 3. Preserve [native frame routing](../Runtime/Application/WindowFrames.md).

- [x] Replace the widget's manager equality gate with a drag session using
  the common policy. Keep capture on the source. Render a non-activating,
  hit-test-transparent preview that follows the cursor across displays
  without reparenting live content. Distinguish desktop from an invalid
  in-app target. Show insertion, stack and edge feedback from the same hit.
- [x] Revalidate after deferred release. Route desktop tear-off and Float
  Panel through the same creation path. Clamp logical bounds per display.
  Cancel on Escape, capture loss, stale geometry or surface destruction.
  Preserve close-to-primary and optional standalone close behavior.
- [x] Verify reorder, split, stack, cross-window redock, denied foreign
  drop, cancellation and window creation failure. Confirm that dragging
  a tab never starts native caption movement.

Exit when a valid desktop release creates exactly one usable floating window,
and a cancelled or rejected drag leaves the original layout untouched.

#### Stage 4 evidence

- Compared UE 5.8.4 `FDockingDragOperation::CanDockInNode`, `OnDragged`,
  `OnDrop` and `DroppedOntoNothing`. Mona uses a caption preview and
  keeps the live body mounted until the deferred transfer. A rejected
  client hit cannot tear off. The source manager must own the exact row
  resolved by the destination, including when two managers reuse a key.
- Tested `2d223b834` plus the Stage 4 diff on macOS arm64 Debug DurinEditor.
  All four authorized desktop `FDockProfileTests.*` passed with native
  windows, injected pointer events and a null renderer. Covered transparent
  preview, source capture and stationary window origin, Escape, capture
  loss, stale geometry, viewport creation failure, reorder, active-tab
  split, stacking, desktop tear-off and redock. Nested wells rejected a
  local panel, transferred a Nomad and rejected a stale registration.
  See `Build/Dock4Native.xml`. Restored `DURIN_ENABLE_APPLICATION_TESTS=OFF`.
- `MonaCoreBoundaryTests` (92/92) and `EditorShellTests` passed.
  `MonaViewportTests` passed 148/149 with the same baseline double-press
  failure at `ViewportDisplaySourceTests.cpp:5842`. All 13 selected layout,
  desktop routing and popup cases passed. `ViewportTests` filtered to
  `FGenericWindowTitleBarTests.*` passed. See `Build/Dock4.xml`,
  `Build/Dock4Routing.xml` and `Build/Dock4Frame.xml`. Physical pointer,
  mixed-DPI and Windows qualification remain in Stage 6.

### Stage 5: Adopt Nomad docking in the editor

Depends on Stage 4. Enable the new policy for production workspace profiles.

- [x] Register Content Browser globally before restore. Switch startup and
  saving to the new format together. Dock into the active child using
  remembered legal placement or a lower split with a stack fallback.
  Keep browser state across moves. Restore the drawer if placement fails.
  Honor pending operations, PIE restrictions and toolkit activation veto.
- [x] Replace `IsBrowserDocked` selection checks with live location lookup.
  Reveal selects a background tab and restores and focuses its actual window.
  Toggle closes the existing docked instance even when another tab is selected.
  Preserve browser path, search, selection, history and subscriptions.
- [x] Retire the fixed Host placement branch, blanket Host drag ban,
  redundant save callbacks and obsolete profile assumptions. Keep legacy
  reads isolated to migration. Update the owning contracts to shipped behavior.

Exit when the browser travels drawer → Level → floating window → global
well → drawer with its state and expected keyboard focus at every step.

#### Stage 5 evidence

- Compared UE 5.8.4 `FContentBrowserSingleton::DockContentBrowserDrawer`
  and its `RegisterNomadTabSpawner` calls. MainFrame binds one tool key
  before restore. The current implementation reuses the view. Acceptance
  covers state, subscriptions and focus without requiring pointer equality.
  The live tree remembers a closed tool's location until its anchor expires.
  Only open placements and hidden keys are durable.
- Tested `8e1f9580a` plus the Stage 5 diff on macOS arm64 Debug DurinEditor.
  `EditorShellTests` and `ContentBrowserWorkflowTests` passed, including
  local split and stack recovery, compact fallback, migration, independent
  resets, navigation, selection and pending reveal. See `Build/Dock5Editor.xml`.
- All five authorized desktop `FDockProfileTests.*` passed. Native windows
  with the null renderer and a browser test double exercised drawer veto,
  search focus, query preservation, float, global background reveal and
  close. See `Build/Dock5Native.xml`. Restored `DURIN_ENABLE_APPLICATION_TESTS=OFF`.
- All 13 selected layout, popup and pointer routing tests passed.
  Full `MonaViewportTests` passed 148/149 with the existing double-press
  failure at `ViewportDisplaySourceTests.cpp:5842`. See `Build/Dock5Routing.xml`
  and `Build/Dock5.xml`. Full editor startup, PIE interaction, Windows
  and mixed-DPI qualification remain in Stage 6.

### Stage 6: Qualify workspace behavior and close the plan

Depends on Stage 5. Follow the [build](../Agents/BuildAndRun.md) and
[test](../Agents/Testing.md) workflows throughout. Start with existing
`DockLayoutTests.cpp`, `EditorShellDesktopTests.cpp` and retained input
coverage. Select owning targets and affected consumers from Stage 0.

- [x] Record revision, targets, environment, results and remaining gaps.
  Reuse applicable passing results. Verify cold startup, restore, missing
  monitor, independent resets, provider removal, dirty edits, compact resize
  and shutdown with multiple windows.
- [ ] Exercise macOS and Windows native capture, caption hit testing, focus,
  mixed-DPI transitions and display removal with copied settings. Record
  each platform separately. Check preview cleanup, redock on close, ordinary
  asset drag into Viewport and editor exit with a floating browser.
- [x] Review dependencies and remove duplicated permission or lifetime
  checks. Verify no editor dependency enters Mona and no platform types
  enter MonaCore. Validate changed documents and plan lifecycle metadata.

Exit when all gates have evidence against the final relevant inputs and
the owning contracts describe the shipped architecture.

#### Stage 6 evidence

Tested `604e73b42` plus the Stage 6 changes on macOS 27.0.1 arm64,
Debug DurinEditor, one 3840 × 2160 display.

- Rechecked Slate 5.8.4 `CanDockInNode`, `DroppedOntoNothing`,
  `OnTabRelocated` and `SaveAllVisualState`. Mona owns drag publication,
  parent changes and session snapshots. Source and destination guards
  cover distinct hosts. Revalidation after callbacks protects against
  withdrawn providers. Kept both checks. Moved repeated window restoration
  and native focus checks into `MWindow::BringToFront`. Module manifests
  and include review found no editor dependency in Mona or platform window
  types in MonaCore.
- `MonaCoreBoundaryTests` (92/92), `MonaViewportTests` (149/149),
  `EditorShellTests` and `ContentBrowserWorkflowTests` passed
  (`Build/Dock6.xml`). Covered provider removal, independent resets,
  compact resize, asset payload and migration. ApplicationCore now keeps
  the default double-click interval when AppKit returns zero without a
  native window. The previous double-press failure passed.
- `ViewportTests` passed 38 selected cases (`Build/Dock6Edits.xml`).
  Covered a live Details slider cancelled before release, pending Outliner
  edits, asset placement, Viewport drop validation, PIE capture handoff
  and scaled caption hit regions.
- Authorized desktop runs passed `EditorShellDesktopTests` /
  `FDockProfileTests.*` (5/5) and `MacOSWindowLifecycleTests` /
  `CustomTitleBar*` (2/2). See `Build/Dock6Native.xml` and
  `Build/Dock6Frame.xml`. Native windows with injected input and the
  null renderer covered capture loss, preview cleanup, veto, search focus,
  redocking and shutdown with Host and Level floats followed by layout
  reload. The browser used a test view. Restored application tests to OFF.
- Built DurinEditor and ran Sandbox twice via DevTool with
  `--exit-after-ticks=5`. Empty settings produced a single render window.
  A copied workspace pointing to an absent display produced the main
  window plus Details (840 × 780 pixels) and Content Browser (960 × 680).
  Both logs recorded five ticks and clean exit. Verified the original
  configuration file hashes after each run. See local logs under
  `Build/Dock6Smoke-sskwyyd8/`.

#### Stage 6 follow-up on floating frames and redocking

- [x] Separate primary bars from floating content and retain command routing.
- [x] Exercise whole-area return, edge splits, veto and stale release.

Compared UE 5.8.4 `SDockingTabWell::StartDraggingTab`, `SDockingArea::OnDrop`
and `FDockingDragOperation::CanDockInNode`. Keep native caption movement
separate from client docking. Mona extends the [existing tab gesture](../Runtime/Application/MonaWidgets.md#session-ownership-and-invocation)
to the free space in a floating well. This allows a local group to return
without closing its window first. A single Nomad retains cross-manager
eligibility. The [primary shell](../Editor/Architecture/Framework/WorkspaceFramework.md#level-surface-and-panel-lifetime)
builds the application menu and Level toolbar once.

Tested `6df4453ae` plus this change on macOS arm64 Debug DurinEditor.
`EditorShellTests`, `MonaCoreBoundaryTests` (91/91), `MonaViewportTests`
(147/147) and `ContentBrowserWorkflowTests` passed in `Build/Dock6Grip.xml`.
All six `EditorShellDesktopTests` / `FDockProfileTests.*` passed with
injected pointer events on native windows in `Build/Dock6GripNative.xml`.
The new case covers moving the existing window, a rejected edit, preserving
a subtree at an edge, changing selection before deferred publication and
appending to a blank well. Restored application tests to OFF.

The first Sandbox run crashed in Metal texture upload and reported an
incompatible Water plugin inventory. Building `SandboxPluginBuild`,
`MetalRHI` and `MonaRHIRenderer` after `DurinEditor` refreshed the dynamic
runtime. Two repeat runs with copied settings restored Content Browser
and Details in separate windows, each with five ticks and clean exit.
See `Build/Dock6Grip-bxe2xtji/engine.log` and `Build/Dock6Grip-drj593to/engine.log`.
Original settings hashes matched after every run. These startup checks
do not establish the visual appearance of the frame.

#### Remaining platform checks

- macOS had one display. Repeat with different display scales and physical
  removal while dragging. Check capture, caption regions, preview cleanup,
  focus and restored window bounds with a copy of the settings.
- Windows was unavailable. Run the native docking and frame cases, then
  repeat the display checks on Windows. Record OS, scales and results.
- In the live editor on each platform, check the primary bars appear only
  once, drag a floating well back to a visible target and verify shortcuts.
  Drag an asset from a floating
  browser onto the Level image, check placement and PIE focus return,
  close to redock, then float again and restart. The automated coverage
  exercises these paths separately.

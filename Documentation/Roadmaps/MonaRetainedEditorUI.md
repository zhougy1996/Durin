# Mona Retained Editor UI Roadmap

Summary: Migrate existing editor workflows to Mona one panel at a time, make the retained workspace the default and retire each superseded ImGui implementation.

Last reviewed: 2026-12-25

Status: Active
Completed:

## Current Status

The [virtualized widget lifecycle handoff](../Plans/MonaVirtualizedWidgetLifecycle.md#stage-4-evidence) is complete. Keep bounded row reuse. Defer binding and layout changes. The split Release replay flags small-scene first-use scroll and range-selection p95, plus one steady scroll p95 miss.

M0 is active at [P1 Stage 0](../Plans/MonaOutlinerEditing.md#implementation-stages). The [P0 read-only pilot](../Plans/MonaRetainedWorldOutliner.md#p0-acceptance-record) passed its revised scope on 2026-12-25. The owner completed the functional review and moved the full native performance comparison to [P2](#p2-window-acceptance). Keep the companion opt-in and ImGui as the default and fallback.

The [first roadmap](MonaRetainedUI.md) closed with adoption on hold. The [deferred acceptance checks](../Plans/Archive/2026-12/MonaPilotAcceptance.md#deferred-acceptance) still govern Details and the game HUD. Migration is the long-term editor goal. A hold keeps the affected surface opt-in and blocks dependent rollout until the owning plan records the fix and passing evidence.

## Outcome

Users can edit levels and assets in a retained workspace without an ImGui dependency on those workflows. During migration they can switch back to a supported immediate surface without losing the world, selection or undo history. Retire duplicate implementations as their replacements prove reliable.

## Feature freeze

The freeze applies throughout this program. Lift it for a workflow once its immediate implementation is retired. Shared shell changes remain subject to the freeze until their own migration is complete.

- Defer new editor-facing features on either UI, new ImGui panels, substantial legacy extensions and new ImGui framework work. Keep the existing workflow as the scope of each migration.
- Continue critical fixes, engine and editor domain work, shared command extraction, compatibility fixes and interaction changes needed for migration. Keep temporary diagnostics isolated from production workflows.
- Let the active panel demonstrate missing Mona capabilities. Implement reusable widget behavior in Mona and editor-specific controls in editor modules. Defer speculative controls, a common ImGui/Mona widget API and unrelated game UI authoring.
- Concentrate implementation on one major panel at a time. Overlap only when integration requires another surface. A completed pilot may await its workspace while the next dependency migrates.

## Milestones

### M0 — World Outliner

Migrate one existing edit at a time. Require parity before matched window acceptance.

- [x] P0: [Retained World Outliner](../Plans/MonaRetainedWorldOutliner.md). Completed 2026-12-25 with browsing, search, shared selection, focus, read-only PIE inspection, bounded rows, teardown, manual review and panel CPU evidence. Both native timing runs belong to P2.
- [x] Between P0 and P1: [Mona Virtualized Widget Lifecycle](../Plans/MonaVirtualizedWidgetLifecycle.md). Completed 2026-12-25 with bounded row reuse, deferred Stages 2 and 3 and the Release regression handoff.
- [ ] P1: [Mona Outliner Editing](../Plans/MonaOutlinerEditing.md). Active. Establish command ownership, then migrate visibility, rename, Actor operations, folder operations and validated drops. Exit with equivalent world, selection and history outcomes across both views, including failures, cancellation, undo, redo and read-only transitions.
- [ ] P2: Mona Editor Panel Acceptance. Start after the P1 handoff. Complete [window acceptance](#p2-window-acceptance) and publish the decision, known regressions, fallback procedure and retrievable measurements. Approval permits M1 and workspace integration. A separate window cannot replace a docked default.

### P2 window acceptance

P2 owns the outstanding ImGui baseline and Mona comparison. Follow the [preserved protocol and budgets](../Plans/MonaRetainedWorldOutliner.md#comparison-protocol). Capture both panels at the same post-P1 revision with matched build, hardware, DPI, viewport, Details and pacing. Record the reference configuration and any agreed changes before capture. Retain raw traces, workload definitions, revision, host order and reproduction steps.

- Replay GrayboxStage15 and 1k/10k wide and nested levels. Cover idle, scrolling, typing and clearing, expand all, range selection and hierarchy moves. Separate first-use and steady scrolling. Investigate the [1k first-use, range and steady p95 misses](../Plans/MonaVirtualizedWidgetLifecycle.md#stage-4-evidence).
- Include P1 live edits, undo and redo, viewport picking, Details refresh, native focus and capture, IME, mixed DPI, level changes, PIE and fallback. Check for lost input, stale presentation and leaked resources.
- Report per-run median and p95 for panel CPU, frame time, native event to first present and incremental private bytes against the closed-panel baseline. Compare each with its matching ImGui allowance. Keep missing correlations and unexplained budget failures open. Require verified fallback and explicit acceptance before advancing.

### M1–M6 — Editor migration order

- [ ] M1 — Details and Property Editor. After P2 approval, resolve the deferred live camera, transaction and control performance checks before expanding the pilot. Migrate existing property types, references, collections, customization and selection behavior. Exit when edits, cancellation, external refresh and undo/redo agree with the immediate panel and reusable property controls serve the retained Details workflow.
- [ ] M2 — Editor Workspace. After M1, integrate Outliner, Details and the scene viewport with menus, toolbars, tabs, docking and floating windows. Prove cross-window drag, focus, command routing, PIE, mixed DPI, layout restore and safe recovery from invalid layouts. Exit with docked Outliner, Details and viewport adopted as the default level workspace, tested rollback and a reachable path to every remaining legacy tool in separately owned windows.
- [ ] M3 — Content Browser. After M2, establish a measured asset browsing baseline and reuse the tree and table controls for folder navigation, search, filtering, asset selection and management. Verify virtualized results, thumbnail lifetime, asynchronous refresh and drag to other panels under measured workloads. Exit with the browser and existing picker workflows adopted in the workspace.
- [ ] M4 — Shared tools and asset editors. After M3, migrate console and utility panels, Texture Editor, Static Mesh Editor, settings and remaining simple tools in that order. Inventory MainFrame, LevelEditor, DurinEd and other editor contributors against actual menu and toolkit entry points. Exit when each in-scope tool opens, performs its existing workflow and reopens on Mona by default.
- [ ] M5 — Material Editor and complex tools. After M4, build graph controls against existing material editing needs. Verify node and connection editing, navigation, selection, history, previews, property changes and save/reopen. Exit when complex workflows are adopted and every production editor entry point has a retained destination.
- [ ] M6 — Legacy cleanup. After M5, close remaining retirement records, remove unused shell integration, switches and adapters, and audit consumers of MonaImGui. Exit when production editing runs without the immediate path and any remaining debug-only consumers have documented owners and scope.

## Panel adoption and retirement

Track each panel in its owning plan through the following states. Record the legacy entry point, shared model and commands, missing controls, comparison evidence and fallback. If a pilot closes before adoption, name the receiving workspace or integration plan in the handoff. That plan owns the remaining checks.

| State | Transition requirement |
| --- | --- |
| Legacy | Keep the existing default under the freeze. Inventory its commands, data, layout and callers before migration. |
| Migrating | Establish the behavior matrix and baseline. Share domain rules and transactions, then implement the retained view and its missing controls. |
| Pilot | Offer an opt-in surface with a working fallback. Verify behavior, failure paths and real-window interaction against the baseline. |
| Adopted | Switch the default only after scoped parity, performance and lifecycle gates pass in the intended host. Verify rollback, layout recovery and access to dependent workflows. Record remaining fallback users and the retirement check in the owning plan. |
| Retired | Verify normal use and restart on the new default. Resolve blocking regressions and migrate remaining callers, saved layouts and fallback dependencies. Remove the old view, switch, obsolete adapters and redundant tests together. Retain shared behavior coverage and verify startup and layout recovery without the old path. |

Apply retirement per panel as soon as these conditions hold. Do not wait for M6. A legacy workspace that still needs the old panel counts as a fallback dependency. Preserve the fallback while that dependency exists.

## Evidence and closure

Use automated checks for edits, cancellation, lifetime and history during development. Capture matched real-window interaction and performance at the owning plan's baseline and acceptance points. Reuse valid evidence for unchanged inputs. Profile refresh, projection and presentation separately before further caching or GPU reuse. Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows.

Close after M0–M6 pass, each production panel reaches Retired for its legacy implementation and lasting contracts are published in Editor Architecture and Runtime. Game HUD adoption, game UI authoring and global removal of ImGui remain outside this program.

## UE alignment and ownership

Use UE 5.8.0 CL 53629095 as a local design reference. Compare observable behavior at each boundary. Keep Durin's existing model, typed controls and editor command ownership.

| UE reference under `Engine/Source` | Durin decision |
| --- | --- |
| `Runtime/Slate/Public/Widgets/Views/STreeView.h` and `SListView` | Keep virtualization, row reuse, navigation and expansion mechanics in Mona. Preserve the editor's selection when a row becomes invisible. |
| `Editor/SceneOutliner/Private/SSceneOutliner.cpp` and `ISceneOutlinerColumn` | Compose search, tree, columns and status in LevelEditor. Use existing named columns where needed. Introduce column registration only with an independent contributor. |
| `ISceneOutlinerHierarchy`, `FActorHierarchy` and pending tree operations | Bind the current hierarchy revision and project ordered children on demand. Coalesce pending edits before publication and measure refresh and projection separately. |
| `ISceneOutlinerMode` and `FActorBrowsingMode` | Keep selection synchronization, command availability and drop validation in editor code. Validate again at commit against the current world. Extract a mode interface when a second use case needs different policy. |

Keep one UI owner per native window. Reuse [shared selection](../Editor/Architecture/LevelEditing/ViewportEditing.md#shared-selection) and [actor structure commands](../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands). No actor, transaction or ImGui types enter MonaCore. Each pilot retains a working immediate fallback.

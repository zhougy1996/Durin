# Console Simplification Plan

Summary: Collapse three MainFrame Console layers into one history model and move command handling, presentation and frame processing to their owners.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

All five stages are complete. MainFrame owns one history and one tool
adapter. Its frame update consumes pending logs and receipts before the
project browser, startup failure and workspace branches. The shell hosts
the same Console widget in the drawer and window.

On 2026-12-29, the Stage 5 changes on `9d60d24cd` rebuilt MainFrame and passed
35 `FConsole*.*:FMainFrame*.*` cases in `EditorHostToolTests` and the
`EmptyDefaultLevelShowsWorkspaceAndExitsNormally` launch smoke on Windows
MSVC x64, `Win64-Debug-DurinEditor`. The latter exercised a real editor
workspace for two ticks and normal shutdown. Automated checks covered
startup overflow, hidden receipts, reopening, cancellation and host teardown.
One editor fixture moved the same Console from a Mona drawer to another
Mona window with test platform windows. It received logs while hidden and
preserved the scrolled row during eviction before resuming follow. No manual
desktop interaction was performed. Project browser and failed startup paths
were reviewed statically. Engine, Sandbox and the generated Ninja manifest
contain no references to the retired layers. Core pending delivery is unchanged.

On 2026-12-29, the Stage 4 changes on `fcb112f27` rebuilt MainFrame and passed
all 33 `FConsole*.*` cases in `EditorHostToolTests` on Windows MSVC x64,
`Win64-Debug-DurinEditor`. Mona widget tests covered wheel scrolling through
front eviction, resuming follow, hidden module search, copying after an issue
filter change and empty results. Native drawer and window checks remain for
final integration.

On 2026-12-29, the Stage 3 changes on `0e03331621` passed all 96 cases in
`EditorHostToolTests` and 52 in `EditorShellTests` on Windows MSVC x64,
`Win64-Debug-DurinEditor`. Two Mona roots exercised remounting the same
Console with active command and search drafts, explicit submission, Escape,
UTF-8 input, recall, completion, filtering, visible copy and hidden unread
logs. Native window transfer and visual scrolling were not manually tested.

On 2026-12-29, the Stage 2 changes on `240d7c09c` rebuilt MainFrame and passed
all 95 cases in `EditorHostToolTests` on Windows MSVC x64,
`Win64-Debug-DurinEditor`. Tests cover mixed eviction, identity across clear,
multiline output, unread accounting and record matching. Widget scrolling
remains a Stage 4 check. Engine and Sandbox have no old record model callers.

On 2026-12-29, the Stage 1 changes on `8f11dbc51` passed `EditorHostToolTests`
on Windows MSVC x64, `Win64-Debug-DurinEditor`. The first run passed all 95
cases but crashed on exit. Moving command cleanup from the service destructor
to explicit module shutdown fixed the exit failure on rerun. Coverage includes
local discovery, collisions, clearing, recall, file output, and both redirector
modes without a Console session. The fixture had no redirectors. Asset repair
itself remains delegated to the unchanged backend.

## Goal

Keep one bounded history per MainFrame. Remove the session, its shared state
and the old record model name. Migrate callers, build manifests, tests and
owning documentation in the stage that changes each contract. Delete obsolete
APIs outright. Do not introduce aliases, forwarding wrappers, a replacement
controller or a second retained log store.

| Owner | Responsibility after migration |
|---|---|
| `FMainFrameContext` | Own history and the host-bound tool adapter. Drain pending logs and poll receipts on the editor thread even when the Console is hidden. |
| `FConsoleHistory` | Store logs and command output together, assign stable row IDs, evict old rows, clear records and track unread important logs. |
| `FConsoleToolAdapter` | Discover commands, resolve collisions, execute tools, supply help and completions, and collect asynchronous results. |
| `MConsole` | Own filters, issue counts, display options, visible row IDs, copy and scrolling. |
| `MCommandLine` | Use the text entry draft and own recall of submitted commands. |
| Asset tooling | Own redirector repair and its command registration. |

UE 5.8 separates output history from widget presentation in
`Developer/OutputLog/Private/OutputLogModule.cpp` and `SOutputLog.cpp`.
Durin can reuse its single view and existing pending buffer. Core logging,
the global command registry implementation and the Toolset protocol stay
outside this refactor.

## Implementation Stages

Work in order. Each stage depends on the preceding stage and should leave
its callers usable. The source entry point is
`Engine/Source/Editor/MainFrame/Private`. Check Engine and Sandbox for
consumers before removing symbols.

### Stage 1: Localize clear and remove shared session state

- [x] Move `asset.fixup_redirectors` out of the session constructor. Register
  and unregister it with the editor asset tooling that owns the operation.
  Preserve both modes, argument checks, feedback and editor availability
  checks. Reuse existing repair logic and remove unused Console dependencies.
- [x] Handle `clear` locally through the same clear operation as the button.
  Keep case-insensitive discovery, `help clear`, completion, collision handling
  and argument diagnostics consistent with the adapter's command catalog.
  Remove global registration and migrate any direct registry callers.
- [x] Delete `FConsoleSessionState`, the weak callback, atomic request,
  request polling and command handles. Store the model directly in the
  remaining session temporarily. Never leave a captured UI pointer in the
  registry, which can execute a copied callback after unregistration.
- [x] Verify clearing resets displayed rows and unread count without touching
  files or command recall. Verify asset command discovery and execution no
  longer depend on constructing a Console. Update [Console Tools](../../../Editor/Architecture/Tools/ConsoleTools.md)
  and the [Console guide](../../../Editor/Guides/Console.md).

### Stage 2: Consolidate records and unread state in FConsoleHistory

- [x] Replace `FConsoleRecordModel` with `FConsoleHistory` throughout source,
  tests and CMake lists, including private sources in
  `Engine/Tests/Native/EngineTests/CMake/SceneAndEditorTests.cmake`.
- [x] Keep one combined bounded sequence for logs, command echoes, multiline
  results, warnings and errors. Move records into it. Preserve stable row
  identity across front eviction and clear. Keep the existing 5,000-row budget.
- [x] Move unread important-log accounting into history. Separate marking
  records read from requesting a scroll. Keep filtering, widget references,
  tool execution and logger polling outside history.
- [x] Cover mixed eviction, multiline output, unread reset and stable IDs
  with focused data tests. Delete fixed enum-count assertions, duplicate
  capacity checks and claims about scrolling from tests that only inspect data.

### Stage 3: Move input and display state into the widgets

- [x] Make `MTextEntry` the sole draft owner. Move bounded recall and
  navigation to `MCommandLine`. Remove mirrored command buffers, setters,
  getters and per-keystroke round trips through the session. Keep command
  validation at the execution boundary.
- [x] Move search text, level and issue selection, time, source, wrapping,
  follow and jump requests to `MConsole`. Remove fixed session buffers,
  truncation helpers and the combined `ReadVisible()` side effects.
- [x] Verify submit, cancellation, UTF-8 input, recall and tab completion.
  Switching between drawer and window must keep the same draft and options.
  A hidden update must not acknowledge unread logs.

### Stage 4: Build the visible list once in MConsole

- [x] Build visible Mona item IDs and issue counts in one traversal when
  history or filters change. Delete `VisibleRecordIndices`, session cache
  invalidation and the second conversion from indices to IDs.
- [x] Use the same selection for rendering and copy. Search includes module
  and message even with source hidden. Counts follow search independently of
  severity. Issue shortcuts preserve the saved minimum. Command output
  remains visible under severity filtering.
- [x] Retain stable virtual-list row lookup. Check manual scroll anchoring
  while rows expire, explicit follow, empty results and copying after a
  filter change. Exercise scrolling through a widget or editor smoke check.
  Remove tests tied to intermediate caches or traversal order.

### Stage 5: Transfer consumption to MainFrame and delete FConsoleSession

- [x] Move history and adapter ownership into `FMainFrameContext`. Use the
  host's editor and existing frame update. Check project-browser, startup
  failure and shell availability branches so an active Console can consume
  logs and receipts independently of widget visibility.
- [x] Drain each pending batch once, append its overflow warning once, and
  collect completed tool results even with both Console surfaces closed.
  Coalesce view refreshes. Connect status-bar unread counts to history.
- [x] Migrate `FWorkspaceShell`, `MConsole`, command input, status bindings
  and tests to their direct dependencies. Disconnect callbacks and release
  views before their owners. Preserve safe shutdown with outstanding receipts.
- [x] Delete the session files, tickable registration and remaining session
  references in manifests and fixtures. Verify startup logs, hidden receipt
  completion, reopening without duplicate records and teardown. Replace
  tests that instantiate or tick a session with checks at the owning boundary.
- [x] Update [Workspace Framework](../../../Editor/Architecture/Framework/WorkspaceFramework.md),
  [Runtime Lifecycle](../../../Runtime/Application/RuntimeLifecycle.md#logging-integration),
  Console Tools and the guide. Remove superseded guarantees. Verify the
  [pending delivery contract](../../../Runtime/Core/Logging.md#pending-records)
  still applies unchanged.

## Validation and Completion

- Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Use affected Console cases in `EditorHostToolTests` and targeted
  asset coverage for the command move. Build MainFrame when private-source
  tests leave its integration uncovered. Reuse applicable passing results.
- At final integration, exercise the drawer and window with the same editor
  instance, including hidden arrivals and scrolling under eviction. Record
  which checks were automated or manual, the revision, environment and any
  remaining gaps in Current Status.
- Confirm no old layer, forwarding API, stale build entry or obsolete active
  contract remains. Validate changed documentation. Close only verified
  checklist items and follow the [plan lifecycle](../../AGENTS.md#archive-workflow).

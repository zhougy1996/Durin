# World Initialization and Host Ownership Plan

Summary: Bind each hosted World once and distinguish context lifetime from active World selection.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 3 passed for R2. See validation limits below.
R2 follows R0 in [Level Lifecycle and Runtime Contracts](../../../Roadmaps/LevelLifecycleAndRuntimeContracts.md).

Stage 0 on 7fb514644 with the ownership probe passed 271 WorldTests.
Initialization had no context inside Init. A second engine selected the
same World and retained a stale context after cleanup by the first.

Stage 1 on 8215b02f1 passed 272 WorldTests and 82 EditorHostToolTests.
Binding now precedes callbacks. Selection rejects a foreign owner or
retired candidate without changing the current World. Exceptions clean
the failed World and remove its context before propagation. The local
strong guard and context registry replace InitializingWorlds.

Stage 2 on 9fe046afd removed SetWorldType and InitializeSubsystems
across Engine, Sandbox and RoadWeaver. Game travel selects first.
Editor and PIE bind before selection. InitWorld accepts a role, host and
scene and leaves activation to the caller. WorldTests (272) and
EditorHostToolTests (82) passed. Python and MCP consumers now observe
R1 queued stops. The official CPU MCP SDK test passed with Windows
site directory processing enabled for the isolated SDK.

Stage 3 on d7f6f5052 reused Stage 2 results on unchanged source.
Win64-Debug-DurinEditor all and all 39 configured direct test consumers
built. The 1,322 passing cases include World, editor, viewport (172 outside
FSceneViewportResourceTests), Physics, Spline, Python, MCP and Sandbox.
Both @road-scene targets and the separate CPU SDK gate passed.
DurinNativeTests stopped in unrelated RHICommandListTests.cpp:3058
on a two-argument Submit call. The individual consumer builds passed.
The R1 viewport resource assertion remains open. Metal and the excluded
cooked water demo were outside this preset. GPU qualification and the
application-hosted Python SDK smoke were not run.

## Goal

Local UE 5.8 UnrealEngine.cpp:16508-16530 selects the travel destination
before InitWorld. World.cpp:2414 and 2687 separate initialization from
new map construction. Keep Durin's concurrent editor and PIE contexts,
independent previews, explicit level activation and deferred cleanup.
Remove duplicate registration and the parallel initializing World list.
Reject foreign or retired candidates before changing selection or scenes.

## Implementation Stages

### Stage 0: Characterize context ownership

- [x] Trace production and test entry points. Probe selection across hosts,
  callback visibility and cleanup. Run WorldTests before changing behavior.

### Stage 1: Bind contexts before subsystem callbacks

- [x] After Stage 0 centralize binding, selection checks and rollback.
  Cover foreign hosts, retirement, callback shutdown and failed initialization.

### Stage 2: Unify World initialization across hosts

- [x] After Stage 1 consolidate role, scene and service initialization for
  Game, editor maps, PIE and preview. Preserve travel timing and failure cleanup.

### Stage 3: Validate consumers and publish ownership

- [x] After Stage 2 follow [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) guidance. Build all for shared headers.
  Verify project consumers, publish contracts and update the roadmap.

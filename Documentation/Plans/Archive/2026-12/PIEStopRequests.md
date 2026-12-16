# PIE Stop Requests Plan

Summary: Coalesce PIE stop requests and retire the play graph at an editor boundary after active consumers finish.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 3 passed for PIE. The independent viewport resource assertion remains open.
This is R1 of [Level Lifecycle and Runtime Contracts](../../../Roadmaps/LevelLifecycleAndRuntimeContracts.md).

Stage 0 on ab41057e3 plus the timer probe passed 269 WorldTests on
Win64-Debug-DurinEditor. Stop restored EditorWorld inside a PIE timer,
before World exit completed. UE queues a request and ends play after
World Tick. Durin tool callers rely on immediate idle completion. Current
startup uses GC readiness and apply has a separate deferred flag.

Stage 1 on 41b303494 migrated native callers, commands, tools and tests.
Tool success acknowledges intent and reports the current state. The editor
drains after World Tick even for idle requests. WorldTests (269),
EditorHostToolTests (81), @road-scene and 172 ViewportTests outside
FSceneViewportResourceTests passed. Full ViewportTests hit an active
pipeline assertion in RHICommandList.cpp:2925, reproduced in isolation
by CreationAndResizeRunAfterEarlierRenderUploads without a PIE session.

Stage 2 on a4b408ed3 passed 270 WorldTests and 82 EditorHostToolTests.
The startup guard owns rollback through BeginPlay. Published failures
use session teardown. A request before publication survives a successful
start and expires with that session. Repeated PreExit retires queued play
once without restoring the editor. Window coverage uses the input fixture.

Stage 3 on caddefe52 passed the Win64-Debug-DurinEditor all build,
LevelMutationTests (83), EditorOperationTests (409), SandboxGameplayTests (15),
both @road-scene targets and 172 ViewportTests outside the resource fixture.
Stage 2 covered World and editor tools on the same code. The full viewport
suite remains blocked as recorded in Stage 1. No interactive window run.

## Goal

Follow local UE 5.8.2 UnrealEd/Private/PlayLevel.cpp:1400 and
EditorEngine.cpp:2463-2507. Separate stop intent from teardown. Every caller, including idle
tools and tests, only requests a stop. Editor Tick consumes the request
after World updates. Keep the play graph, scene, history and editor suspension
valid through callbacks. Startup failure and host shutdown own their cleanup.
Preserve R0 exit reasons, render fences and deferred transaction cleanup.

## Implementation Stages

### Stage 0: Characterize PIE stop ownership

- [x] Trace request, startup, apply, Tick, window and shutdown callers.
  Probe host selection inside a play timer. Record baseline World tests.

### Stage 1: Drain stop requests at safe host boundaries

- [x] After Stage 0 use a World operation query independent of GC. Coalesce
  requests during play and apply. Drain at editor boundaries. Verify timer,
  streaming, pause, repeated requests, history and idle stop.

### Stage 2: Unify startup cancellation and host retirement

- [x] After Stage 1 cover requests before and after publication. Remove
  startup-specific teardown and apply-specific stop flags. Keep shutdown
  authoritative. Verify restoration, retry, window close, EndPlay reason
  and no editor reactivation on shutdown.

### Stage 3: Validate PIE consumers and publish contracts

- [x] After Stage 2 follow [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) guidance. Build all for shared headers.
  Check editor tools, gameplay, transactions and project consumers.
  Document timing and limits and update the roadmap.

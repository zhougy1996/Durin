# Level Lifecycle and Ownership Plan

Summary: Share level attachment and removal across World hosts and preserve gameplay ownership inside hidden instances.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 4 passed. P0 is complete.
This is P0 of the [Level System UE Alignment roadmap](../../../Roadmaps/Archive/2026-12/LevelSystemUEAlignment.md).

Stage 0 on 4ad740ef4 with the characterization changes, Win64-Debug-DurinEditor.
WorldTests and EditorHostToolTests passed. Adding the same-level owner assertion
alone failed after hide in RepeatedMapPlacementsHaveIndependentResidencyAndGameplay.
Root attach sees membership before registration. Detach sees the binding after
unregistration. Streaming shown observes completed registration and host play,
hidden sees neither. Editor selection changes after shown. The editor trace
uses the real LevelAssetEditorTests fixture. Rollback must pair the attachment
batch, unwind acquired registrations and clear membership and binding before
releasing residency. Only two World bulk-destruction callers were found, both
in Engine tests. Root attachment also reaches Sandbox and RoadWeaver tests.

Stage 1 on 020979c50 plus the ownership changes passed all 259 WorldTests
on Win64-Debug-DurinEditor. The workspace search leaves only DLevel bulk
destruction. Editor and project consumer validation remains for Stage 4.

Stage 2 on 0d734ea11 plus attachment changes passed 260 WorldTests and
EditorHostToolTests FLevelMapLifecycleTests.ChildContentAndPlacementSaveToTheirOwningMaps
on Win64-Debug-DurinEditor. LevelSwitchRetainsBothLevelsAcrossCallbackCollectionRequests
caught early retirement of the previous root. Release now follows the new
attachment callbacks. The injected root registration failure leaves an empty
host and the same level successfully retries.

Stage 3 on 9c97cee78 plus retirement changes passed @world (WorldTests and
LevelMutationTests) and all 79 EditorHostToolTests on Win64-Debug-DurinEditor.
The injected EndPlay failure was reported after sibling cleanup. Repeated hide
emitted one event. Switching editor placements restored the root selection at
hide and registered the same authored actor again on the second placement.

Stage 4 verified revision `2707e16e4` on Windows MSVC x64 with
`Win64-Debug-DurinEditor`. Reused Stage 3 @world and EditorHostToolTests
results for identical runtime and test inputs, including preview, PIE restore,
editor placement and mutation coverage. SandboxGameplayTests (15 cases) and
@road-scene (RoadEditorIntegrationTests and RoadSceneIntegrationTests) passed.
RoadViewportQualificationTests compiled. GPU qualification was outside the
changed behavior. Targeted coverage follows the direct lifecycle callers
because module-wide selection also includes unrelated rendering and asset
tests. Only documentation changed after those runs. No P0 gates remain.

P1 handoff. Production root calls are in MapChangeHandler, EditorEngine and
PreviewScene. Recheck project fixtures including SandboxGameplayTests and
RoadWeaver editor, scene and viewport tests. RequestLevelTransition callers
are confined to Engine tests for native gameplay, lifetime, mutation, timers,
subsystems and tick scheduling. Preserve their callback, GC and stop coverage
when retiring replacement semantics.

## Goal

Make the lifetime of an actor relationship independent of component registration.
Give root levels, editor placements and runtime instances one synchronous scene
lifecycle. Keep the current root API until P1. Leave map publication, streaming
request policy, incremental work and package instancing to later plans.

## Selected decisions

- Outer establishes structural ownership. A World owns active membership through
  `Levels`. During detach, a departing level may still expose its World for
  cleanup after leaving membership. Use membership for spawn and iteration.
  Keep the existing hidden-instance spawn rejection and offline authored spawn.
- A live same-level gameplay owner survives hide and reactivation, including
  during RemovedFromWorld callbacks. Clear weak owner edges crossing the
  departing boundary in either direction before callbacks. Never restore a
  destroyed owner. Unloading drops instance residency without copying
  relationships to the next instance. Editor source unmount keeps authored objects.
- Remove `DWorld::DestroyAllActors`. Its existing behavior only targets the
  root. Migrate deliberate bulk destruction to the intended DLevel. World
  shutdown and streaming withdrawal use their lifecycle paths.
- Keep the World operation guard, deferred stop requests, binding serial,
  callback revalidation and host GC boundary. Share private operations under
  the caller's existing scope. Avoid a second operation stack, a second
  membership list or a set of caller-specific boolean switches.

## Observable order

| Boundary | Required observations |
|---|---|
| Attach | Validate ownership, apply placement frame if any, bind World and insert membership in final order before subsystem attachment. Register ticks and components after attachment notifications. |
| Enter play | A playing host dispatches BeginPlay after registration to surviving eligible actors. A stopped host waits for World BeginPlay. OnLevelShown follows successful activation only. |
| Remove | Withdraw membership, reset editing selection if needed and cut crossing owner edges. Repair possession and view targets before streaming EndPlay. Preserve access to cleanup services. |
| Retire | Route RemovedFromWorld for the departing play interval once. Respect prior World EndPlay. Retire ticks, bound timers and registrations, notify subsystems in reverse order, reset the registry and clear the World binding. |
| Complete | Notify hidden only for a previously shown instance. Release residency and notify unloaded only on withdrawal of a loaded instance. Restore editor placement transforms on unmount. |

World shutdown and root replacement retain their existing stop and timer-reset
semantics. Hiding one level must leave unrelated timers and controllers intact.
A failed mount unwinds only acquired state. A failed replacement does not
promise resurrection of a previously retired root.

UE references under `Engine/Source/Runtime/Engine/Private` include
`World.cpp` AddToWorld and RemoveFromWorld, `Level.cpp`
RouteActorEndPlayForRemoveFromWorld, `Actor.cpp` RouteEndPlay and
`LevelActor.cpp` DestroyActor. The weak cross-boundary owner rule and the
shared root path are Durin choices. Compare the current
[operation boundaries](../../../Runtime/World/LevelSystem.md#world-operation-boundaries)
and [subsystem contract](../../../Runtime/World/WorldSubsystems.md) before editing.

## Implementation Stages

### Stage 0: Characterize observable lifecycle boundaries

- [x] Trace `SetRootLevelInternal`, `MountEditorLevel`, `ShowStreamingLevel`,
  `HideStreamingLevel` and shutdown through WorldCore.cpp, LevelStreaming.cpp,
  World.cpp, Level.cpp and WorldSubsystem.cpp in Engine. Check all source and
  test roots in Durin.dworkspace for bulk destruction and root callers.
- [x] Extend WorldLifetimeTests.cpp and WorldSubsystemTests.cpp with a common
  event trace for stopped root, playing stream and editor mount. Capture
  membership, GetWorld, selection, registration, BeginPlay and notifications.
  Reuse existing failure injection and mutation fixtures.
- [x] Reproduce same-level owner loss on hide locally. Record the observed
  sequence and baseline selection. Commit passing characterization coverage,
  pairing the permanent ownership regression with its fix in Stage 1.
- [x] Exit when traces separate shared ordering from host policy and identify
  the cleanup obligations after each failed attachment step.

### Stage 1: Separate gameplay ownership from membership

- [x] After Stage 0, update RemoveLevelMembership in WorldCore.cpp to clear
  crossing edges only. Exercise same-level, incoming and outgoing owners,
  including inspection from EndPlay, re-show, owner destruction and reload.
  Retain the cross-level expectation in WorldActorTests.cpp.
- [x] Remove the World bulk destruction declaration and definition in World.h
  and WorldCore.cpp. Migrate WorldPlayTests.cpp, WorldLifetimeTests.cpp and
  any additional consumers. Exercise explicit destruction with a sibling
  level present.
- [x] Exit when the owner matrix passes, sibling actors survive level-local
  destruction and no World wrapper calls remain across the workspace.

### Stage 2: Share level attachment and activation

- [x] After Stage 1, extract a private World attachment operation from
  SetRootLevelInternal and ShowStreamingLevel. Pass final insertion position
  from the caller. Keep instance creation, authored ordering, placement frame
  and streaming delegates with the placement path.
- [x] Use DLevel activation routines for actor snapshots, component registration
  and play dispatch. Recheck binding, membership and pending stop or withdrawal
  after callbacks. Preserve complete subsystem batches and editor admission.
- [x] Pair partial attachment with cleanup on exception, shutdown or target
  reversal. Test root and streamed registration failures, including retry,
  subsystem pairing, empty failed membership and absence of shown events.
- [x] Exit when all three hosts pass the trace with one registration traversal
  and no stranded render, physics or tick state.

### Stage 3: Share removal and rollback

- [x] After Stage 2, route normal detach and partial rollback through the same
  World removal and DLevel retirement routines. Keep root-wide timer reset,
  streaming controller fallback, editor transform restoration and resource
  release at their owning boundaries.
- [x] Continue cleanup after callback errors and report the first failure
  after restoring invariants. Verify reverse teardown, repeated hide, shutdown
  from callbacks, self-destruction, selection fallback and unmount/remount.
- [x] Exit when failed and successful activation both have balanced teardown,
  no duplicate EndPlay or stale registrations, and unrelated levels retain
  play, camera, timers and physics state.

### Stage 4: Validate consumers and publish the contract

- [x] After Stage 3, follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Validate Engine and affected consumers
  in Engine, Sandbox and RoadWeaver. Cover World ownership, play, mutation,
  subsystem, timer and tick tests plus editor placement, preview and PIE
  restoration. Exercise project fixtures that attach levels. Expand build
  scope if the shared World header prevents reliable bounded coverage.
- [x] Record the tested revision, selection, applicable reused results and
  remaining risks. Update Level System and affected subsystem and editor
  contracts. Validate documentation and update P0 in the roadmap.
- [x] Exit when all applicable gates pass and the remaining root replacement
  consumers and deferred transition tests are identified for P1.

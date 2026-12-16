# Level Lifecycle and Runtime Contracts Roadmap

Summary: Give each World lifecycle transition one owner and simplify gameplay, streaming and partition contracts across hosts.

Last reviewed: 2026-12-16

Status: Active
Completed:

## Current Status

[R0](../Plans/Archive/2026-12/WorldExitAndDeferredCleanup.md) completed with explicit
cleanup and gameplay rollback. [R1](../Plans/Archive/2026-12/PIEStopRequests.md) completed with queued stops
and editor-owned teardown.
[R2](../Plans/Archive/2026-12/WorldInitializationAndHostOwnership.md) completed with a single
World initialization entry point and host binding before service callbacks.
R3 and R4 are ready for independent planning.
This follows
[Level System UE Alignment](Archive/2026-12/LevelSystemUEAlignment.md). The earlier
conditional package instancing and nested placement gates still apply.

## Outcome

Engine owns host association and selection. World owns lifecycle dispatch
and membership. GameMode owns player policy. Streaming entries decide their
next action. Partition supplies spatial demand and priority. Use the local
UE 5.8.2 runtime and editor as behavioral references. Keep asynchronous map
travel, asset isolation, reversible editor suspension, explicit startup
requirements and safe callback boundaries.

## Milestones

Each milestone has an independent implementation plan when its dependencies
pass. Each plan records its regression cases and updates its owning contracts.

- [x] R0: **World Exit and Deferred Cleanup**. No prerequisite. Separate
  teardown from cleanup. Exit when repeated retirement, deferred requests
  and throwing callbacks finish without skipped work or leaked startup actors.
- [x] R1: **PIE Stop Requests**. Requires R0. Queue stop at the editor owner
  boundary. Remove startup and apply-specific stop paths and GC readiness
  checks from business logic. Verify startup, Tick, streaming, apply, window
  close and shutdown restore or retire exactly once.
- [x] R2: **World Initialization and Host Ownership**. Requires R0. Centralize
  context binding and World initialization. Reject foreign and retired Worlds.
  Cover Game, PIE, editor, preview and unpublished initialization failure.
- [ ] R3: **Gameplay Bootstrap and Travel Intent**. Requires R2. Give play
  intent one representation. Create GameMode before startup-level callbacks
  and share player creation with restart. Verify all mode selections, missing
  starts, travel retry and startup placement dependencies.
- [ ] R4: **Level Membership and Streaming Actions**. Requires R2. Separate
  binding, query membership and visibility. Derive pending actions in one
  place. Verify partial transitions, hidden instances and editor remounts.
- [ ] R5: **Shared Streaming Scheduling**. Requires R4. Merge direct and
  partition pending work. Keep spatial queries in partition. Exit when
  withdrawal progresses under direct load, stable entries stay idle and
  sparse probes and deterministic placement iteration still pass.
- [ ] R6: **Incremental Work Coverage**. Requires R4 and R5. Measure snapshot,
  controller and owner scans and startup work. Bound Game startup activation
  across frames, preserve explicit blocking drains and report remaining
  atomic costs separately from measured gains.
- [ ] R7: **Legacy Contract Removal**. Requires R1, R3 and R6. Audit remaining
  duplicate state, preview caches, virtual hooks and test-only APIs. Remove
  unused contracts with workspace-wide consumer checks and document justified
  exceptions. Local removals can ship with the owning milestone.

## Completion

Close once all milestones have passing evidence and the lasting runtime and
editor contracts reflect the implemented behavior. Use the repository
[build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows.

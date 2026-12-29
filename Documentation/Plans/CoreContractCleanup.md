# Core Contract Cleanup Plan

Summary: Remove representation and scheduling guarantees from Core, migrate consumers in place and preserve coverage of observable behavior.

Last reviewed: 2026-12-29

Status: Active
Completed:

## Current Status

Stage 0 established the review rule in [Code Quality](../Development/Standards/CodeQuality.md#test-observable-behavior).
Stage 2 is complete for the selected scope. Stage 3 is next.

On 2026-12-29, revision `4b3da47f4` plus this commit's Stage 2 changes ran on
windows-msvc-x64, `Win64-Debug-DurinEditor`. CoreUtilityTests (129) and
GameplayTagsTests (16) passed. EditorHostToolTests passed 91 of 92 cases,
including all console, name-pool tool and presentation cases. The only failure,
`FLevelMapLifecycleTests.SaveAllCancellationBelongsToOneEditorTask`, reproduced
alone. The package stayed dirty after the second save. Investigation was
deferred at the user's request. Its cause is unresolved. The sole subsequent
native change extended the owned-history test through shutdown. CoreUtilityTests
passed again, and the other targets' inputs were unchanged.

The configured console target is EditorHostToolTests. Searches across Engine
and Sandbox found no retired API or schema consumers. Durin.natvis reads the
unchanged block pointers and offsets. The private queue tests pause consumption
without exposing logger internals and cover overflow and shutdown wakeup.

On 2026-12-29, revision `28ac71f37` plus the Stage 1 source and test changes
in `4b3da47f4` passed CoreUtilityTests (128), CoreConcurrencyTests (344) and
StaticMeshRenderPreparationVulkanTests (6) on windows-msvc-x64,
`Win64-Debug-DurinEditor`, with Vulkan for static mesh rendering. Only this
plan changed after testing. Renderer command and pipeline caches use stable
indices and live entries. The Vulkan suite covers replacement and drawing
through those consumers. The production integration build remains in Stage 6.

The display table hashes folded bytes, so the former case-sensitive routing
helper could miss its intended shard. The internal collision test now checks
that index storage actually grew using private index totals.

## Goal

Allow replacement of Core storage, dispatch and scheduling algorithms without
rewriting public behavior tests. Remove obsolete mechanisms alongside their
guarantees. A stage may break source APIs and diagnostic schemas. Change the
owner, all consumers, fixtures, tools and documentation together. Delete the
old surface in the same migration. Leave no aliases, forwarding overloads,
dual schemas, feature switches or compatibility paths.

Preserve persisted identities and canonical bytes, archive bounds and failure
atomicity, file publication, math precision and orientation, resource lifetime,
thread affinity and ordered render fences. Keep internal safety invariants
where their implementation enforces them. An algorithm may still have focused
white-box tests. Do not expose its internals merely to keep those tests alive.

## Execution and evidence

Run stages in order. Before each API change, search source and test roots for
every project in [Durin.dworkspace](../../Durin.dworkspace), including Engine
and Sandbox. Follow indirect uses through macros, callbacks, tool names,
schemas and generated bindings. Record any newly discovered requirement and
its owner before changing the decision. Move business ordering to the consumer
that needs it. Never silently weaken a safety property to simplify a test.

Each stage closes after its checks pass and the affected contracts and public
headers agree. Follow [Testing](../Agents/Testing.md) and
[Build and Run](../Agents/BuildAndRun.md) for owner and consumer coverage.
Build uncovered consumers separately. Record tested revision, selections,
preset, environment, outcomes and remaining gates in Current Status. Follow
[documentation validation](../Agents/Documentation.md#validate-changes)
for each documentation change.

## Implementation Stages

### Stage 0: Establish the replacement rule

- [x] Add the implementation replacement test to the shared code quality
  standard, including the risk of coverage silently disappearing and the
  lifetime of algorithm-specific tests.

### Stage 1: Decouple tests from representation

- [x] In CoreUtilityTests replace the duplicated shard hash, fixed shard IDs and
  fill thresholds in NameTests with bounded round trips, concurrent interning,
  case and suffix identity, and retained views across growth. Exercise collision
  and resize paths inside the table fixture if those paths still exist.
  Keep the independent FPackageId vectors.
- [x] Remove exact page counts, allocation sequences and alignment-based page
  detection from PagedSparseArrayTests. Use controlled allocation failure.
  Verify address stability across growth, hole reuse, rollback, destruction
  and eventual resource release. Check Renderer command and state caches.
- [x] Replace TaskSchedulerTests bit masks and reserved numeric holes with
  named target, lane, priority and invalid-input behavior. Keep any necessary
  encoding checks local to the encoder. Check failure reasons without matching
  private C++ expressions. Preserve diagnostics that are themselves supported output.
- [x] Verify CoreUtilityTests, CoreConcurrencyTests and affected Renderer
  coverage. Review each removed
  assertion against the surviving failure it detected. Keep race and ownership
  tests for the current queue implementation until its replacement is safe.

### Stage 2: Collapse name and logging diagnostics

- [x] Replace public shard vectors, block geometry and per-table deltas with
  aggregate name and byte counts. Remove the MainFrame four-block reservation
  and block-based API. Require measured startup need before introducing another
  reservation mechanism. Check debugger visualizers separately from telemetry.
- [x] Migrate NamePoolToolset, the `core.namepool/stats` schema, help and
  ConsoleToolAdapterTests together. Preserve read-only discovery and meaningful
  totals. In GameplayTagsTests verify rejected names never enter the pool
  through a non-inserting lookup or isolated logical count.
- [x] Make effective category and module the log record interface. Remove
  direct CategoryOverride dependencies from ConsoleSession and LoggerTests.
  In [Logging](../Runtime/Core/Logging.md) specify safe owned reads and
  isolation from consumer callbacks without prescribing the lock topology.
- [x] Gate dispatch in a controlled fixture to fill the queue, reject eligible
  records, resume dispatch and verify an ordered drop summary. Remove the
  requirement that ordinary concurrent producers must overwhelm the logger.
- [x] Verify CoreUtilityTests, GameplayTagsTests, EditorHostToolTests tool coverage and
  MainFrame console behavior. Check history gaps, reliable flush and shutdown
  with blocked producers. Confirm old fields are absent from every tool surface.

### Stage 3: Make multicast listener order unspecified

- [ ] Audit registrations and removal paths, including AssetTools rename,
  directory and deletion notifications. Move required sequences into explicit
  owner operations before changing traversal. Audit raw targets destroyed by
  another callback and concurrent unregistration separately.
- [ ] Remove registration order and immediate physical compaction guarantees.
  Each eligible binding runs at most once per broadcast. Additions wait for a
  later broadcast. Nested broadcasts observe the bindings then eligible.
  Same-thread removal and clear suppress pending calls. Pin weak targets for
  the call and skip expired bindings. Do not promise cancellation of a callback
  already in flight on another thread.
- [ ] Simplify Delegate.h where these rules permit. Evaluate removal of full
  list copies and per-listener shared flags independently. Keep callbacks
  outside internal locks and preserve thread-safe mutation and reentrancy.
- [ ] Replace exact call traces with membership, multiplicity and lifetime
  checks. Let whichever listener runs first remove the other. Verify nested
  broadcasts, clear, weak expiry and concurrent mutation in CoreTests and
  exercise affected editor consumers with a different traversal order.

### Stage 4: Simplify limiter completion and waiting

- [ ] In [Task System](../Runtime/Core/TaskSystem.md#public-behavior-contracts)
  and TaskConcurrencyLimiter.h remove FIFO slot assignment, the precise
  handoff relative to capture destruction and support for draining the same
  limiter from a body or its capture destructor. Move such joins to the owner.
- [ ] Define completion after producers stop as all accepted bodies having
  returned. Callers must not infer capture retirement from completion.
  Scheduler shutdown still drains captures. Keep unique active slots, the
  concurrency limit, exactly-once execution and accepted work after handle loss.
- [ ] Add a passive `IsCompleted()` query. Migrate polling to it and callers
  relying on `Wait(0)` for progress to an explicit helping wait. A zero timeout
  only polls. Positive deadlines stop new help once expired and cannot preempt
  a running callback. Preserve progress when every worker is occupied.
- [ ] Verify CoreTests limiter coverage and RenderResourceLifecycleTests with
  an occupied worker. Show that polling runs no user code, helping can complete
  the batch without pumping render-local work, and shutdown retires captures.

### Stage 5: Separate scheduler progress from queue mechanics

- [ ] Remove public physical queue depth and graph accounting APIs. Keep
  accurate internal admission, completion and shutdown accounting. Remove
  public pump entry counts. Preserve the private progress signal used by
  PumpGameQueuesForShutdown. Migrate Launch, DurinEd, RenderCore and tests.
- [ ] Allow immediate unlinking or deferred retirement after a claim. Replace
  residual-depth and graph-node assertions in TaskSchedulerTests, ParallelFor
  and limiter tests with exactly-once execution, joined iterations, capture
  safety, result visibility and eventual retirement under racing claims.
- [ ] Drop the Normal-lane return marker and exact unrelated callback prefix
  from the public wait contract. Permit prompt return on completion. Preserve
  targeted retraction isolation, named owner affinity, reentrancy restrictions,
  timed wait boundaries, ordered render commands and fence coverage.
- [ ] Move default worker sizing, standby rounding and wake heuristics to
  implementation notes. Retain explicit configuration limits, eligible lanes,
  single-thread operation, blocking progress and ready serial pipe FIFO.
  Update TaskSystem.md, public headers and internal invariants together.
- [ ] Verify Core task, pipe, lifecycle and threading cases plus affected
  Launch, editor, RenderCore and RHI coverage. Include occupied workers,
  simultaneous waiters, nested joins, delayed prerequisites, shutdown and
  restart. Check that removing an already claimed delivery would also pass.

### Stage 6: Verify the workspace migration

- [ ] Search all projects and current documentation for retired APIs,
  diagnostic keys and old ordering assumptions. Review remaining white-box
  checks against their algorithm owner. Remove unused helpers and test hooks.
- [ ] Build all native production targets once for final integration because
  shared Core templates and exported interfaces reach indirect consumers
  across DLL boundaries. Verify affected native tests separately, including
  consumer cases discovered during migration. Reuse [applicable results](../Agents/Testing.md#choose-execution)
  and close any uncovered paths against final inputs.
- [ ] Record final evidence, validate documentation and confirm the lasting
  contracts reside in their owning domains before completing the plan.

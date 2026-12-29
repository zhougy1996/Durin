# Core Contract Cleanup Plan

Summary: Remove representation and scheduling guarantees from Core, migrate consumers in place and preserve coverage of observable behavior.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

Stage 0 established the review rule in [Code Quality](../../../Development/Standards/CodeQuality.md#test-observable-behavior).
All stages are complete. On 2026-12-29, revision `f1c12f162f` passed the
`all` production build on windows-msvc-x64, `Win64-Debug-DurinEditor`. Only
this plan changed after verification.

Stage 6 passed 577 cases. CoreUtilityTests (128), GameplayTagsTests (16),
EditorHostToolTests (92), ContentBrowserDataTests (93) and
StaticMeshRenderPreparationVulkanTests (6, Vulkan) passed in full.
EditorOperationTests passed 239 and skipped two reparse-point cases because
Windows denied file and directory symlink creation. The Stage 2 Save All
cancellation failure did not recur in the current editor suite. Focused
runs passed CoreObjectTests
`PackageObserversSeeCommittedGarbageStateAndRestoredExports` and both
SandboxGameplayTests overlap cases named under Stage 3.

The 797 Stage 5 passes below apply to the same native revision, fixtures,
preset and runtime settings. The Apple-only qualification remains unexecuted
on this Windows host. No performance qualification is claimed.

Engine, Sandbox and current documentation have no remaining consumers of
retired interfaces, diagnostic fields or ordering guarantees. The private
name-index totals also feed production diagnostics. The table collision and
low-level delivery fixtures exercise their own algorithms. No unused hooks
were found. The debugger still reads the name storage directly.

The lasting rules live in [Name Pool Diagnostics](../../../Editor/Architecture/Tools/ConsoleTools.md#name-pool-diagnostics),
[Logging](../../../Runtime/Core/Logging.md), [multicast notifications](../../../Runtime/Core/ModularFeaturesAndModuleRetirement.md#feature-contract)
and [Task System](../../../Runtime/Core/TaskSystem.md). Later logging work superseded
the Stage 2 category, history and flush details with module-only records,
single-consumer pending delivery and nonblocking queue admission.

### Earlier verification

On 2026-12-29, Stage 5 revision `f1c12f162f`
built Launch on windows-msvc-x64, `Win64-Debug-DurinEditor`. Passing tests
were CoreConcurrencyTests (335), LaunchArgumentTests (21), RenderContractTests
(199), RHIThreadTests (13), EditorAssetWorkflowTests (45), TextureTests (168),
AsyncTaskPilotLifecycleTests (1) and AssetMetadataQueryTests (13).
CoreConcurrencyQualificationTests passed the two selected cases in
FTaskCapacityQualificationTests and FGameThreadTaskQueueQualificationTests.
This is correctness evidence only. The Apple-only AsyncTaskPilotQualificationTests
migration received static review.

The first run exposed a Stage 3 ordering dependency in AssetMetadataQueryTests.
The restored-export check now observes query publication instead of expecting
the registry listener to have run during package notification. The full target
passed on rerun. No other tested inputs changed. A review of Engine and Sandbox
found no remaining public depth or graph count calls. Claim tests now permit
immediate removal and check execution, visibility and eventual release.

Stage 5 keeps the existing pump result so shutdown and other callers can
detect progress without a second interface. Like UE 5.8, the current named
wait can use a return task internally. Neither physical removal counts nor
the sequence of unrelated callbacks before return belong to the contract.

On 2026-12-29, Stage 4 revision `a82438d787`
passed CoreConcurrencyTests (339) and RenderContractTests (199) on
windows-msvc-x64, `Win64-Debug-DurinEditor`. The latter includes
RenderResourceLifecycleTests.cpp. Only this plan changed after testing.

The Engine and Sandbox audit found only tests using zero-timeout help or
joining from a capture destructor. The owner now joins explicitly. Coverage
includes passive polling, deadlines during helping and blocking, concurrent
waiters, capture retirement at shutdown and render-thread help with the sole
worker occupied and render-local work left pending.

On 2026-12-29, Stage 3 revision `a33a45577b` ran
on windows-msvc-x64, `Win64-Debug-DurinEditor`. CoreConcurrencyTests (345)
and ContentBrowserDataTests (93) passed. EditorOperationTests passed 239
cases and skipped two reparse-point cases because Windows denied symlink
creation. SandboxGameplayTests passed both selected overlap cases,
`FallingPawnCrossesThinTriggerInOneGameplayTick` and
`OnlyAcceptedStepUpSegmentsCrossOverheadTrigger`. Only documentation changed
after testing.

Engine and Sandbox had no production callers of multicast `Num()`. AssetTools
publishes the rename batch after processing the saves. The directory sources
project the same changes independently, and package deletion notifies before
garbage marking. Sandbox overlap checks order distinct events. None requires
listener order. The modular feature test disconnects and destroys a pending
raw receiver. Concurrent removal still requires external lifetime coordination
for raw targets. Broadcast now walks the initial range backwards, copies one
callable at a time and defers compaction while that list is in use.

On 2026-12-29, Stage 2 revision `b7f6b8b5af` ran on
windows-msvc-x64, `Win64-Debug-DurinEditor`. CoreUtilityTests (129) and
GameplayTagsTests (16) passed. EditorHostToolTests passed 91 of 92 cases,
including all console, name-pool tool and presentation cases. The only failure,
`FLevelMapLifecycleTests.SaveAllCancellationBelongsToOneEditorTask`, reproduced
alone. The package stayed dirty after the second save. Investigation was
deferred at the user's request. The cause was not established. The sole subsequent
native change extended the owned-history test through shutdown. CoreUtilityTests
passed again, and the other targets' inputs were unchanged.

The configured console target is EditorHostToolTests. Searches across Engine
and Sandbox found no retired API or schema consumers. Durin.natvis reads the
unchanged block pointers and offsets. At that stage the private queue tests paused consumption
without exposing logger internals and covered overflow and shutdown wakeup.

On 2026-12-29, revision `28ac71f37` plus the Stage 1 source and test changes
in `4b3da47f4` passed CoreUtilityTests (128), CoreConcurrencyTests (344) and
StaticMeshRenderPreparationVulkanTests (6) on windows-msvc-x64,
`Win64-Debug-DurinEditor`, with Vulkan for static mesh rendering. Only this
plan changed after testing. Renderer command and pipeline caches use stable
indices and live entries. The Vulkan suite covers replacement and drawing
through those consumers.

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
every project in [Durin.dworkspace](../../../../Durin.dworkspace), including Engine
and Sandbox. Follow indirect uses through macros, callbacks, tool names,
schemas and generated bindings. Record any newly discovered requirement and
its owner before changing the decision. Move business ordering to the consumer
that needs it. Never silently weaken a safety property to simplify a test.

Each stage closes after its checks pass and the affected contracts and public
headers agree. Follow [Testing](../../../Agents/Testing.md) and
[Build and Run](../../../Agents/BuildAndRun.md) for owner and consumer coverage.
Build uncovered consumers separately. Record tested revision, selections,
preset, environment, outcomes and remaining gates in Current Status. Follow
[documentation validation](../../../Agents/Documentation.md#validate-changes)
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
  In [Logging](../../../Runtime/Core/Logging.md) specify safe owned reads and
  isolation from consumer callbacks without prescribing the lock topology.
- [x] Gate dispatch in a controlled fixture to fill the queue, reject eligible
  records, resume dispatch and verify an ordered drop summary. Remove the
  requirement that ordinary concurrent producers must overwhelm the logger.
- [x] Verify CoreUtilityTests, GameplayTagsTests, EditorHostToolTests tool coverage and
  MainFrame console behavior. Check history gaps, reliable flush and shutdown
  with blocked producers. Confirm old fields are absent from every tool surface.

### Stage 3: Make multicast listener order unspecified

- [x] Audit registrations and removal paths, including AssetTools rename,
  directory and deletion notifications. Move required sequences into explicit
  owner operations before changing traversal. Audit raw targets destroyed by
  another callback and concurrent unregistration separately.
- [x] Remove registration order and immediate physical compaction guarantees.
  Each eligible binding runs at most once per broadcast. Additions wait for a
  later broadcast. Nested broadcasts observe the bindings then eligible.
  Same-thread removal and clear suppress pending calls. Pin weak targets for
  the call and skip expired bindings. Do not promise cancellation of a callback
  already in flight on another thread.
- [x] Simplify Delegate.h where these rules permit. Evaluate removal of full
  list copies and per-listener shared flags independently. Keep callbacks
  outside internal locks and preserve thread-safe mutation and reentrancy.
- [x] Replace exact call traces with membership, multiplicity and lifetime
  checks. Let whichever listener runs first remove the other. Verify nested
  broadcasts, clear, weak expiry and concurrent mutation in CoreTests and
  exercise affected editor consumers with a different traversal order.

### Stage 4: Simplify limiter completion and waiting

- [x] In [Task System](../../../Runtime/Core/TaskSystem.md#public-behavior-contracts)
  and TaskConcurrencyLimiter.h remove FIFO slot assignment, the precise
  handoff relative to capture destruction and support for draining the same
  limiter from a body or its capture destructor. Move such joins to the owner.
- [x] Define completion after producers stop as all accepted bodies having
  returned. Callers must not infer capture retirement from completion.
  Scheduler shutdown still drains captures. Keep unique active slots, the
  concurrency limit, exactly-once execution and accepted work after handle loss.
- [x] Add a passive `IsCompleted()` query. Migrate polling to it and callers
  relying on `Wait(0)` for progress to an explicit helping wait. A zero timeout
  only polls. Positive deadlines stop new help once expired and cannot preempt
  a running callback. Preserve progress when every worker is occupied.
- [x] Verify CoreTests limiter coverage and RenderResourceLifecycleTests with
  an occupied worker. Show that polling runs no user code, helping can complete
  the batch without pumping render-local work, and shutdown retires captures.

### Stage 5: Separate scheduler progress from queue mechanics

- [x] Remove public physical queue depth and graph accounting APIs. Keep
  accurate internal admission, completion and shutdown accounting. Keep
  the pump return value as a progress signal, including for
  PumpGameQueuesForShutdown. Audit Launch, DurinEd and RenderCore and migrate
  consumers that depend on exact counts.
- [x] Allow immediate unlinking or deferred retirement after a claim. Replace
  residual-depth and graph-node assertions in TaskSchedulerTests, ParallelFor
  and limiter tests with exactly-once execution, joined iterations, capture
  safety, result visibility and eventual retirement under racing claims.
- [x] Drop the Normal-lane return marker and exact unrelated callback prefix
  from the public wait contract. Keep the current internal marker but allow
  prompt return on completion. Preserve
  targeted retraction isolation, named owner affinity, reentrancy restrictions,
  timed wait boundaries, ordered render commands and fence coverage.
- [x] Move default worker sizing, standby rounding and wake heuristics to
  implementation notes. Retain explicit configuration limits, eligible lanes,
  single-thread operation, blocking progress and ready serial pipe FIFO.
  Update TaskSystem.md, public headers and internal invariants together.
- [x] Verify Core task, pipe, lifecycle and threading cases plus affected
  Launch, editor, RenderCore and RHI coverage. Include occupied workers,
  simultaneous waiters, nested joins, delayed prerequisites, shutdown and
  restart. Check that removing an already claimed delivery would also pass.

### Stage 6: Verify the workspace migration

- [x] Search all projects and current documentation for retired APIs,
  diagnostic keys and old ordering assumptions. Review remaining white-box
  checks against their algorithm owner. Remove unused helpers and test hooks.
- [x] Build all native production targets once for final integration because
  shared Core templates and exported interfaces reach indirect consumers
  across DLL boundaries. Verify affected native tests separately, including
  consumer cases discovered during migration. Reuse [applicable results](../../../Agents/Testing.md#choose-execution)
  and close any uncovered paths against final inputs.
- [x] Record final evidence, validate documentation and confirm the lasting
  contracts reside in their owning domains before completing the plan.

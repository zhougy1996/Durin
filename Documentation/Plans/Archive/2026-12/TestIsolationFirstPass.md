# Test Isolation for Content Browser, Package Persistence and Material Render Proxies Plan

Summary: Remove test-only production state and callbacks while preserving deterministic coverage of asynchronous work, save admission, cache reuse and material publication.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

All six stages complete. The first pass removed the selected production hooks and counters. Remaining fixture access is listed below.

### Stage 5 evidence

Final source revision `ef1005863`, Windows MSVC x64, Win64-Debug-DurinEditor.
The combined run passed all eight targets (ContentBrowserDataTests,
ContentBrowserWorkflowTests, ThumbnailTests, StaticMeshThumbnailTests,
PackagePersistenceTests, TextureImportWorkflowTests, MaterialRuntimeTests
and MaterialEditorInteractionTests). Water, RoadViewportQualificationTests,
RoadWeaverEditor and Sandbox built. Stage 3's focused Vulkan and qualification
runs apply unchanged at `dfd12416e`. Subsequent edits concern browser data,
thumbnail code, their tests and documentation. No timing baseline was taken.

Workspace searches found no remaining references to the removed symbols
or replacement production callbacks. The surviving friend declarations grant
compile-time access without runtime branches or storage. The model and query
fixtures bind synthetic presentation records and wait for pending tree work.
Normal provider captures cannot supply arbitrary synthetic rows. Panel tests
drive preference rollback without a live UI. Asset provider tests compare
retained package identity across revisions, which identical displayed rows
cannot distinguish. Material tests exercise owner retirement and resource
republication while retaining private parameter values. These existing
privileges remain outside the removed injection paths and are candidates
for a separate fixture review. No new privileges were added.

The existing save, binding and thumbnail behavior remains in force. The
qualification log column removal is recorded in Stage 3. The duplicate
attribute-conversion finding in [Engine code complexity](../../../Investigations/EngineCodeComplexity.md)
was addressed by `ef1005863`.

### Stage 4 evidence

Windows MSVC x64, Win64-Debug-DurinEditor, `dfd12416e` plus Stage 4.
ContentBrowserDataTests, ContentBrowserWorkflowTests, ThumbnailTests and
StaticMeshThumbnailTests passed. Twelve invalid tree requests retained
eight useful diagnostics. Panel presentation and log routing are unchanged.
The data target does not depend on UI headers. Read native types directly
there instead of adding that dependency or reproducing the UI conversions.
Snapshot cancellation already clears tree state. The remaining synthetic
fixture supplies presentation records without simulating provider I/O.

The shared pool returned to its reference baseline after both panels released
their cards. Disk tests distinguish warm hits from forced misses with equal
fingerprints. Using the outstanding handles for admission removed a redundant
count and unused copies of the path and serial. Temporarily retaining completed
handles stalled the 12-image failure batch and failed the new test within
five seconds. The mutation was removed. No task-count accessor is required.

### Stage 3 evidence

On Windows MSVC x64, Win64-Debug-DurinEditor, `efbfccb7f` plus Stage 3,
MaterialRuntimeTests, MaterialEditorInteractionTests and the Vulkan
TextureCompletionBatchRefreshesEffectiveUsersOnce case passed. The
DynamicInstanceUpdateWorkloads qualification case passed with all six rows.
It never creates proxies. A trial using applied deltas reported zero for
all six, so remove proxy and estimated byte columns from that workload.
Keep exact commit checks there and publication checks in the real Vulkan
workload. No timing acceptance or GPU performance claim. Editor counters
remain cumulative. A recording proxy forwards reloads to the real mesh
implementation. No new production access is needed.

### Stage 2 evidence

PackagePersistenceTests and TextureImportWorkflowTests passed on Windows
MSVC x64, Win64-Debug-DurinEditor, `fe1c5cd4f` plus Stage 2. The adapter
test fills the shared queue once with small file-only packages, verifies
Busy and retries the actual asset. CoreDObject independently exercises the
retained byte budget. Both fixtures drain on teardown. No test setter remains.

### Stage 1 evidence

On `aada76b73` plus the Stage 1 changes, ContentBrowserDataTests and
ContentBrowserWorkflowTests passed twice on Windows MSVC x64,
Win64-Debug-DurinEditor. Both providers, the query module and ContentBrowser
rebuilt. No workspace source, plugin or test uses the old status callback.
The fixture arms a bounded pause only for the selected request, so no path
dispatch is needed. Real directory tests cover direct and recursive captures,
a pre-cancelled token, a removed directory and replacement with a file.
In-flight cancellation is tested at the compiled provider boundary. Removed
the per-entry visit counts and the dummy directory used to trigger a pause.

### Stage 0 evidence

- Windows MSVC x64, Win64-Debug-DurinEditor, baseline `0b13dd13c`.
  ContentBrowserDataTests, ContentBrowserWorkflowTests, PackagePersistenceTests,
  TextureImportWorkflowTests, MaterialRuntimeTests and ThumbnailTests passed
  before experiments and again with only the navigation change retained.
- An empty compiled provider alongside the real providers paused navigation.
  Omitting cancellation in `RequestItemsSnapshot` failed the new token check
  even though the latest directory won. The remaining entry callbacks pause
  work or count visits. No production caller supplies a status override.
- A temporary test admitted 64 distinct small saves, waited for disk writes,
  received immediate Busy on the next save and recovered capacity after drain.
  The existing fixture drains in teardown. An exact-limit probe succeeded
  before admission and failed with one retained save. One byte over failed.
- Replacing PNG contents with equal-length invalid bytes and restoring the
  timestamp broke direct decode but preserved the warm hit. Deliberately
  retaining completed tasks passed the failed-image state check and failed
  only the handle check (one retained). Stage 4 replaces the observation
  through queue admission.
- A recording static mesh proxy installed through existing test access saw
  one update and both changed slots after reload. Delegate to the real proxy.
  Direct `ApplyTo` is not exported. No new export or scene ownership change
  is necessary. The two linked lifetime plans cover different concerns.
- Workspace searches found only qualification log output for queued counts
  and payload estimates. Preserve the roadmap's publication requirement and
  editor publication/cache reads. The fallback reason already reports invalid
  material data. All temporary probes and deliberate regressions were removed.

## Goal

Exercise the same production paths in tests and ordinary builds. Prefer real
inputs and lifecycle transitions, then doubles behind existing interfaces.
Keep synchronization, observation and fault scheduling in test fixtures.
Preserve production diagnostics used by operators and tools.

Do not add test-only virtual methods, callback parameters, mutable globals,
compile-time variants or a shared injection framework. Moving a setter to a
private header still leaves the production dependency. Keep unrelated proxy
ownership changes, scheduler redesign and other modules' hooks out of scope.

For each removal, identify a regression the replacement would detect. Prove
the replacement before deleting the last check. If a reliable test would
require greater production intrusion, retain the smallest existing observation,
record the precise gap and revisit the decision before closing that item.

## Implementation Stages

### Stage 0: Establish behavior and removal criteria

- [x] Map each candidate below to production readers, tests and surviving
  guarantees. Search Engine, Sandbox, RoadWeaver, plugins and reporting scripts
  before changing shared APIs or measurement output. Check concurrent
  [proxy lifetime](../../UEMaterialProxyLifetimeCleanup.md) and
  [ownership](../../UEMaterialRenderProxyOwnership.md) work for overlap.
- [x] Establish focused passing baselines for affected cases. Resolve the
  following choices with small fixture experiments before migrating each area.
  Record the result and any changed decision in Current Status.
  - Can a compiled test provider suspend real model work and observe
    cancellation without touching individual directory entries?
  - Can a save test hold all admitted completions until explicit retirement,
    including on assertion failure? Can the byte limit be tested independently?
  - Can a warm cache hit be distinguished from a successful re-decode, and
    completed task retention from normal publication?
  - Which qualification outputs still have consumers? Can the existing scene
    boundary observe the target component's complete binding update?
- [x] For each uncertain replacement, demonstrate a distinguishing negative
  case or a temporary local regression that makes the new check fail. Remove
  any temporary changes before committing. Record remaining coverage gaps.

### Stage 1: Move Content Browser scheduling into test providers

Depends on Stage 0. Keep the [provider contract](../../../Editor/Architecture/Assets/ContentBrowserData.md)
independent of filesystem probes.

- [x] Reuse `FVirtualBrowserQuerySource` and its compiled capture in
  `ContentBrowserQueryTestSupport.h`. Gate selected requests by path and
  recursion in tests. Signal entry, allow cancellation, and release on every
  exit before joining workers. Use bounded waits without sleep-based ordering.
- [x] Migrate the `SetEntryStatusQueryForTesting` cases. Hold A while B and C
  arrive, then verify only C publishes and B avoids redundant work. Cover
  latest search, stale tree results, reveal, invalidation scope, outstanding
  thumbnail demand and shutdown. Observe deferred recursion at the provider
  boundary and stable ancestor results during child requests.
- [x] Keep real temporary-directory tests for recursive discovery, missing
  entries, diagnostics and cancellation. Separate provider cancellation from
  actual file traversal. A provider double alone cannot prove both.
- [x] Delete `FEntryStatusQuery`, both setters, model storage, forwarding,
  captures and the per-entry branch. Migrate both query methods, the compiled
  filter interface, all providers, direct callers and test doubles together.
  Retain cancellation tokens and normal filesystem error handling.
- [x] Pass `ContentBrowserDataTests` and `ContentBrowserWorkflowTests`.
  Repeat the gated cases to check teardown and stale publication. Confirm no
  production capture signature carries the former filesystem callback.

### Stage 2: Exercise real package save admission

Depends on Stage 0. Follow the [save ownership contract](../../../Runtime/ObjectSystem/PackagePersistence.md).

- [x] Use small distinct packages and destinations with the real 64-operation
  limit. Wait for disk writes without ticking retirement. Verify the next
  submission completes immediately with `Busy`, writes no file and starts no
  disk work. Drain, check admitted results, and prove a subsequent save succeeds.
  Ensure cleanup drains before releasing packages or deleting temporary files.
- [x] Check exactly 256 MiB, one byte over, and retained bytes reducing
  remaining capacity through existing `CheckAsyncAdmission` on the game thread.
  Use a small admitted save and an otherwise admissible probe to detect missing
  detached-byte accounting without allocating a huge fixture. Keep the slot
  limit clear during this check.
- [x] Retain the Engine adapter test for typed `Busy` propagation through
  `SavePackageAsync`, immediate completion and no side effects. Remove the
  duplicate completion assertion. Closed admission returns `ShuttingDown`
  and cannot substitute for capacity exhaustion.
- [x] Remove `SetAsyncSaveLimitsForTests`, both hard-coded restoration paths
  and mutable limits. Keep immutable production limits and the existing poll,
  drain and shutdown operations. Pass `PackagePersistenceTests` and
  `TextureImportWorkflowTests` with no leaked work or changed global limits.

### Stage 3: Remove redundant material proxy instrumentation

Depends on Stage 0. Preserve the [scene binding contract](../../../Runtime/Rendering/Scene/SceneRepresentation.md)
and [material measurement commitments](../../../Roadmaps/MaterialSystem.md).

- [x] Observe updates for the target primitive through the existing scene or
  proxy interface. Apply the received update on the render thread to distinct
  initial slots. Detect split updates, missing slots and unrelated changes.
  Keep the real reload test for shared slots and stable primitive identity,
  single-slot edits and invalid-size rejection. Remove `BindingUpdateCount`.
- [x] Drive invalid indices, mismatched types and NaN through real evaluation.
  Assert failure, safe representation and the applicable `MaterialDataInvalid`
  diagnostic. Remove `RepresentationValidationFailureCount` and duplicate
  exact-count checks. A general fallback count alone cannot identify the cause.
- [x] Keep editor reads of `PublicationCount` and `ResolutionCacheMissCount`.
  Replace global resets with scoped before/after samples after relevant work
  drains. Remove `ResetMaterialRenderProxyCounters` once unused.
- [x] Remove routine payload estimation, its parameter walks, queue arguments,
  `CopiedMaterialPayloadBytes` and unused material `GetPayloadBytes` methods.
  Retire unused output columns explicitly. Preserve exact commit and publication
  checks. Distinguish queued work from applied work before retiring
  `QueuedPublicationCount`. Keep a required metric if no equivalent exists
  and document its reader. Never relabel estimated input bytes as actual copies.
- [x] Pass `MaterialRuntimeTests`, compile affected editor and
  `MaterialQualificationTests` consumers, and verify any changed measurement
  output under its applicable qualification conditions. Keep rendering
  integration coverage for changed render behavior. Make no timing claim from
  removal of instrumentation alone.

### Stage 4: Simplify Content Browser diagnostics and thumbnail tests

Depends on Stage 0. Recheck shared query changes if Stage 1 has landed.

- [x] Delete the unread model suppression getter, total and fixture reset.
  Remove upstream `SuppressedDiagnosticCount` propagation only after checking
  public consumers. Verify bounded storage, useful diagnostics, panel messages
  and logging with excess failures.
- [x] Remove the duplicate `FixtureAttributes` conversions. Reuse existing
  helpers for setup, assert raw types and literal expected values in conversion
  tests. Use records for presentation tests and real capture for lifecycle
  tests. Reduce `SetSnapshot` writes to private model caches and request state.
- [x] Prove warm reuse with a valid cached object and a source that cannot
  decode under the same fingerprint. Verify the fingerprint and a cold failure
  control. Keep real missing, corrupt, changed-source and incompatible-settings
  cases. Remove `SourceDecodes`, its dedicated mutex and obsolete disk-cache
  stats wrapper once covered. Leave shared object-store measurements alone.
- [x] Replace `GetAssetReferenceCountForTesting` assertions with per-key
  visibility, cross-panel independence, prefetch expiry and actual release.
  Verify cancellation, idempotent shutdown, rejected late requests and
  retirement of completed decode handles before removing
  `GetTrackedTaskCountForTesting`. Empty lookup or failed decode alone does
  not establish release. Keep one focused lifetime check if necessary.
- [x] Pass `ThumbnailTests`, `ContentBrowserWorkflowTests` and affected
  `ContentBrowserDataTests` cases. Check cold and warm paths independently.

### Stage 5: Verify the final production boundaries

- [x] Repeat the symbol and consumer audit on the final tree. Account for
  every retained test dependency with its concrete regression, cost and
  reason a test-side replacement failed. Confirm deleted hooks did not
  reappear as renamed callbacks, flags, counters, locks or conditional builds.
- [x] Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  guidance. Validate owning modules and affected consumers across all workspace
  projects. Reuse applicable results and rerun affected selections after
  shared changes. Record tested revision, configuration, environment, targets,
  negative controls and outstanding gates. Keep raw reports under `Build/`.
- [x] Review the diff against [observable behavior](../../../Development/Standards/CodeQuality.md#test-observable-behavior).
  Update changed long-lived contracts in their owning documents, validate
  documentation and close only evidence-backed checks. No line-count quota.

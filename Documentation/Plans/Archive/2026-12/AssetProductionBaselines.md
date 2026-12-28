# Asset Production Baselines Plan

Summary: Audit scheduling contracts and measure the existing scene, editor and package paths before redesigning them.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P0 of [Asset Production and Persistence](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md)
is complete. P1 can start with bounded staging and shared completion handling.
The evidence covers `44c280c35` plus this stage's final code and fixtures on
Windows x64 MSVC, `Win64-Release-DurinEditor`. The four whole targets
`AssetPackageTests`, `PackagePersistenceTests`, `SceneImportTests` and
`ThumbnailVulkanTests` passed together. Subsequent edits were documentation only.

## Goal

Identify the owner and observable guarantee behind each scheduling test.
Measure production code with the existing Tracy integration and native fixtures.
Do not implement a second scheduler, serializer or renderer to estimate costs.
Retire accidental test constraints now where today's public behavior permits it.
Change public failure semantics with their consumers in the owning milestones.

## Implementation Stages

### Stage 0: Audit contracts and measure production paths

- [x] Map each roadmap test to callers and replacement observations.
- [x] Record first save and resave across sizes, mixed payloads, shared scene
  dependencies, a slow branch and cold, cached and disabled previews.
- [x] Verify phase attribution, record limitations and select follow-up gates.
- [x] Validate changed tests and documentation under the repository
  [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

## Contract audit

The [roadmap inventory](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md#contracts-and-tests-to-retire)
names the original tests. The following decisions distinguish assertions that
can go today from behavior that still has a consumer. The audit covered Engine
and Sandbox source and native tests.

| Observation | Consumer and disposition |
| --- | --- |
| Preparation order | Import feedback and both scene dialogs consume progress and readiness. They do not advance work. Replace `PreparationVisitsEachOutputOnceInPublicationOrder` now with preview identity, progress bounds, unique imported paths and saved catalog entries. Partial candidate cancellation needs a nonempty strict subset, not exactly one tick. |
| Large scene and retirement | The large scene test checks completeness above 16 packages. Keep that regression input. The waiting test constructs an unrelated replacement solely to hold the global gate. Delete that coupling in P3 when `FSceneImportState::Advance` no longer waits for it. Keep true replacement tests in CoreDObject. |
| Competing imports | Both dialogs and level placement consume a single success and assume no visible output on shared failure. In P3 reserve identities before publication and test exclusivity independent of which request wins. P4 must migrate placement and task reports before allowing partial success. |
| Cancellation after submission | `AdvanceSave` indexes the next pair by the length of the saved prefix. The one-save outcome is real today. P1 replaces that cursor and the exact-one assertion together. Stop admission, drain submitted work, compare every path against files, dirty state and catalog, then retry only eligible failures. |
| Sequential failure and frozen input | Engine stops at the first failure. Editor saves can continue and prompt for retry. MainFrame exit, LevelEditor and AssetTools need an aggregate decision. Content Browser needs individual diagnostics. Preserve frozen membership across callbacks and stable reporting. Move continuation policy above the writer and retire the prefix assumption in P1. |
| Generated and authored previews | The two Vulkan save tests cover actual capture and cache refresh. The browser can generate missing previews. P2 moves synchronous rendering expectations to explicit capture while keeping saved preview readability and authored data preservation. |
| Partial or empty overrides | The instance test explicitly selects an edited parent. Keep the parent unchanged and preserve type-safe partial matches. P6 must expose losses in preview and execution before making zero matches inadmissible for automatic selection. |

Keep the async dirty protocol. `FPackageSaveOperation::OnSubmitted` clears
dirty only for ordinary authored saves and suppresses the completion clear.
Failure restores the original dirty indication. The post-capture edit test
already checks live and saved values separately. A second version counter
would duplicate that guarantee for this workload.

## Capability gaps

- The async admission limit is checked against encoded bytes after capture.
  It does not bound capture scratch memory. P1 must own backpressure before
  capture, distinguish temporary saturation from a single oversized output
  and preserve an explicit failure for the latter.
- The engine loop retires completed async saves. The native scene host pumps
  editor ticks without that loop. A retained slot can outlive a completed task.
  Count pending and charged bytes separately. Do not add a private test drain
  to make large headless imports appear viable. P1 needs one owner for
  retirement across hosts.
- Package registration shares replacement's global scans. A batch-size knob
  could multiply scans. P3 must prove fresh registration independent of scene
  size before P4 partitions publication.

## Measurements

Follow the [baseline protocol](../../../Development/Build/Profiling.md#asset-production-baselines).
Local raw samples live in `Build/AssetProductionBaselines/` on the test host.
Each of `batch`, `preview` and `scene` has three fresh-process `-plain-N.log`
samples without capture and one `-trace.log` paired with timestamped Tracy
and CSV files. These artifacts are ignored by Git. Use the successful traces
dated 20261227 at 131646, 131640 and 131633 respectively. The whole-target
receipt is `Build/NativeTestResults/Win64-Release-DurinEditor/batch-9ac0980b5598.xml`.

Median synchronous editor call time in milliseconds, three disconnected runs
per cell, no GPU previews or deliberate file cache eviction.

| Packages | First | Resave | Mixed resave | First packages/s |
| ---: | ---: | ---: | ---: | ---: |
| 10 | 99.41 | 89.65 | 82.24 | 100.6 |
| 100 | 1,051.54 | 882.83 | 949.80 | 95.1 |
| 500 | 5,094.50 | 4,619.32 | 5,068.83 | 98.1 |
| 2,000 | 20,654.61 | 18,698.76 | 21,583.73 | 96.8 |

All saves succeeded and produced one catalog broadcast per package. At 2,000
packages the first call blocked for 19.84 to 21.10 seconds. Largest detached
output was 487 bytes on first save and 262,656 bytes on mixed resave in the
trace. The serial path holds one encoded output at a time. The 10-package
slow listener pass took 111.67 ms median. In the trace, commit including
listeners rose from 19.17 to 38.96 ms for the same payload sizes.

The separate traced 2,000-package first save took 28.45 s. Stage took 13.10 s,
commit 7.32 s, preparation 6.38 s and catalog publication 72 ms. Capture
(435 ms) and encoding (71 ms) are inside preparation. Stage plus commit
accounted for 72% of that sample. Even the traced resave spent 10.84 s
staging and 3.84 s committing out of 18.44 s. The trace includes file
checks and callbacks. It cannot assign these costs to physical disk bandwidth.

The three-output scene took 110.86 ms median after submission. Median longest
host tick was 17.24 ms and median compilation-phase tick sum was 15.29 ms.
The trace measured 3.40 ms building, 0.64 ms materializing, 5.09 ms starting
compilation and 2.96 ms publishing. Three reference scans across preparation,
commit and retirement consumed 2.25 ms in total. Peak pending saves were one
(4,561 bytes), versus three retained slots (8,361 charged bytes).

Ten Vulkan meshes took 166.82 ms median without generated previews, 420.27 ms
cold and 148.00 ms cached. The trace recorded ten generations totaling
143.02 ms in the cold pass and none in the cached pass. These are diagnostic
samples without an exclusive GPU lane. They cannot establish GPU regression
limits or predict Bistro timings.

## Follow-up gates

- P1 must demonstrate overlap on independent packages and bounded admission
  with no stranded slots after drain, including a headless run larger than
  64 saves. Preserve conflict, cancellation and post-capture edits. Compare
  three disconnected same-host runs against a fresh control. Require lower
  median caller stall and no loss of median throughput at 2,000 packages.
  Measure the remaining preparation cost before introducing worker encoding.
- Investigate repeated directory creation in `FFilePackageWriteOperation::Stage` and
  `FFileHelper::SaveArrayToNewFile` at the owning layer. Keep exclusive create,
  destination revalidation and rollback. Preserve file safety across races.
  Catalog batching is a notification policy improvement. The measured catalog
  time alone does not justify a registry redesign.
- P2 must remove synchronous readback from bulk saving and preserve authored
  previews. P3 must reach zero global replacement scans for fresh packages.
  P4 must show independent completion with a stalled dependency. A delayed
  save listener only measures synchronous callback blocking, so a compile
  dependency test remains part of P4.

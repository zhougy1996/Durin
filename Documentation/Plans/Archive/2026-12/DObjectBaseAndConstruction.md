# DObjectBase and Object Construction Plan

Summary: Give Durin objects one identity initialization path, remove redundant construction and keep registration and destruction ownership explicit.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

All five stages passed. [Stage 1](#stage-1-results)
eliminated the six surviving allocations. [Stage 2](#stage-2-results)
kept the existing hierarchy and separated identity initialization from
registration without changing class layout, registration timing or slot reuse.
[Stage 3](#stage-3-results) retained post-construction registration and
consolidated destruction transitions and storage release.
[Stage 4](#stage-4-results) confirmed the allocation savings across both
PIE workloads and verified Editor and Game consumers.
This work can ship independently of [World and PIE](WorldSceneAndPIELifecycle.md).
Use PIE for integration and leave scene retirement to its owner.

## Goal

Construct one complete object per successful request. Initialize identity
once. Extract a native `DObjectBase` only if ordinary construction and bootstrap
can share meaningful work. Keep `DObject` as the reflected root, public
object type and owner of higher-level behavior. A caller should be able to
tell when storage exists, when identity is valid, when lookup succeeds and
who destroys the object on each failure path.

### Source comparison and decisions

UE paths are relative to `D:/Programs/UE_5.8/Engine/Source/Runtime/CoreUObject`.
Follow symbols if the local version differs.

| Boundary | UE 5.8 reference | Durin decision |
| --- | --- | --- |
| Allocation | `Private/UObject/UObjectGlobals.cpp`, `StaticAllocateObject` constructs a lightweight `UObjectBase`. `StaticConstructObject_Internal` invokes the class constructor. | [DObjectGlobals.cpp](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/DObjectGlobals.cpp) constructs a complete temporary `DObject` only for fresh storage. Named overwrite destroys the old object and proceeds directly to the class constructor. Converge on one placement construction. |
| Identity | `Private/UObject/UObjectBase.cpp`, `UObjectBase::UObjectBase` calls `AddObject`. `Public/UObject/UObjectBase.h` uses `NoInit` for fields established before the class constructor. | [Object.cpp](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/Object.cpp) already initializes identity from `FObjectInitializer`. Prefer an ordinary native base constructor in the same C++ lifetime. Avoid reading header bytes left by an ended lifetime. |
| Publication | Inspect UE `UObjectBase::AddObject`, `FUObjectArray` and `Public/UObject/ObjectMacros.h` together to see what exists during construction. | [ObjectMacros.h](../../../../Engine/Source/Runtime/CoreDObject/Public/DObject/ObjectMacros.h) constructs the requested class. Durin then adds it to the array and eligible package exports before `PostInitProperties`. Preserve this order through Stage 2. Decide early visibility separately. |
| Destruction | Trace `UObjectBase::~UObjectBase` and UE `Private/UObject/GarbageCollection.cpp` through final deletion. | [ObjectLifecycle.cpp](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/ObjectLifecycle.cpp) owns GC routing. [DObjectArray.cpp](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/DObjectArray.cpp) owns slot identity, indices and serial reuse. Keep one owner for each operation. A base destructor must never repeat registry removal or virtual teardown. |

### Minimal design

- If extraction passes the Stage 2 decision, move the single copies of name, class, Outer, object flags and internal
  flags from [Object.h](../../../../Engine/Source/Runtime/CoreDObject/Public/DObject/Object.h)
  into a native base. Keep construction purpose with the code that consumes
  it. Use one initializer for resolved identity and purpose-derived flags.
  Keep deferred static class registration explicit where the class is unknown.
- Prefer a protected base constructor and direct inherited identity queries.
  Preserve deletion through the virtual `DObject` destructor. Do not expose a
  second public creation API or require registry clients to downcast a base
  subobject before the complete object exists.
- Leave owned containers, property overrides, loaded version data, Cook
  caches, serialization, GC callbacks and package policy on their existing
  owners. Keep rename and reparent operations indexed. Never introduce a
  second slot index, registry, initialization flag or per-object allocation
  merely to match UE layout. Exclude `DObjectBaseUtility`, parallel GC,
  a new handle format and general allocator work.

## Implementation Stages

### Stage 0: Trace identity and measure construction

- [x] Read the [source comparison](#source-comparison-and-decisions) and
  [minimal design](#minimal-design). Trace fresh allocation, named
  overwrite, class bootstrap and deferred registration, CDO and default
  subobjects, generated objects, package loading and duplication. Include
  direct native and stack test objects that bypass `NewObject`. Search the
  source, plugins, tests and code generators of all workspace projects.
- [x] Record a compact matrix for allocation, base and derived constructor,
  array insertion, export registration, post-init and destruction. For each
  boundary identify legal reads, lookup by name, class enumeration, key and
  weak resolution, child creation and cleanup owner. Inspect initializer
  expressions and custom class constructors for reads through
  `ObjectInitializer.Obj` before the base lifetime begins. Distinguish using
  an address as a placement target or index key from dereferencing it.
  Inspect both DHT constructor modes, including initializer forwarding and
  the source of all five identity inputs when a class uses `TClass()`.
- [x] Classify all writes to name, Outer, class, flags and purpose. Identify
  which are duplicate stores and which perform package, hierarchy or cache
  updates. Record whether any real constructor needs registry visibility.
  Choose the smallest base that removes duplicate work. Record the decision
  before changing registration order.
- [x] Establish the [measurement protocol](#measurement-protocol) and
  [contract tests](#contract-tests) below. Exit with a caller inventory,
  reproducible baseline and deletion list. Keep temporary probes out of
  shipping code.

### Stage 1: Construct the complete object once

Requires the Stage 0 lifetime audit, constructor inventory and baseline. Isolate this fix so it can
be measured and reviewed independently of the class layout change.

- [x] Reduce `StaticAllocateObject` to correctly sized and aligned storage.
  Remove the preliminary placement construction, unused parameters and the
  three-argument `DObject` constructor after migrating any genuine callers.
  Use the existing initializer and class constructor for both storage paths.
  Preserve the original allocation alignment when overwriting with a base type.
- [x] Preserve the current registration boundary. A throwing constructor
  leaves raw storage and possibly registered children. Retire those children
  without calling methods on a dead Outer, release any reserved slot and
  free storage once. A post-init exception leaves a constructed registered
  object for ordinary garbage processing. Keep these paths distinct.
- [x] Migrate the unregistered fixtures in `ZPropertyValueSnapshotTests.cpp`,
  `ReflectedPropertyViewTests.cpp` and `PropertyViewTestSupport.h` without
  registering them. Run
  `CorePropertyValueSnapshotTests` and `EditorPropertyTests` alongside
  `CoreObjectTests` for construction, overwrite and failure. Repeat the
  allocation probe. Exit when the provisional container allocation stacks
  disappear, surviving allocations are accounted for and each request has
  one complete construction attempt. Do not credit this saving to Stage 2.

### Stage 2: Centralize object identity and decide on DObjectBase

Requires Stage 1 and its passing lifetime tests.

- [x] Compare the remaining ordinary and bootstrap work after Stage 1. Record
  the common initialization that extraction would remove. If it would only
  move fields or forward accessors, keep the existing hierarchy and remove
  redundant writes in place. Otherwise extract the minimal base above.
  Initialize identity from the existing initializer before derived constructor code runs. Keep static
  bootstrap and flag-only native construction valid. Verify inherited
  transactional flags and template, transient and generated purposes.
- [x] Remove proven duplicate assignments. In particular, test whether
  `SetOuterPrivate(Params.Outer)` only repeats the constructor and whether
  `AddObject(Name, ReusedSlot)` can consume the established name. Handle the
  late name assignment in `DeferredRegister` explicitly. Preserve real
  reparenting checks, rename notifications and top-level asset admission.
- [x] Verify DHT still treats `DObject` as the root. Inspect generated
  superclass links, class size and alignment, property offsets, placement
  constructor calls and virtual deletion across module boundaries. Measure
  `sizeof` and `alignof` for the root and representative subclasses.
- [x] Exit with one identity representation, no additional heap allocation,
  no duplicate reflected fields and passing construction and reflection
  tests. Account for any layout growth. If extraction only adds forwarding
  layers, record the evidence and revise the design before expanding it.

### Stage 3: Resolve registration timing and simplify teardown

Requires Stage 2. Default to publication after successful native construction.

- [x] Compare the Stage 0 visibility matrix with UE. If no consumer needs
  earlier lookup, retain the existing order, document why and close this
  decision without adding a second registration path.
- [x] Only move registration earlier for a demonstrated constructor use
  that removes more special handling than it creates. First prove safe
  access during partial construction, nested creation, recursive same-name
  rejection, exception rollback and GC exclusion. Keep package callbacks
  and virtual calls away from incomplete objects. Reject a design requiring
  a shadow registry, duplicate publication or widespread readiness checks.
- [x] Audit slot detach, reuse and release alongside ordinary GC. Remove
  duplicate cleanup only when the same owner has the same live state.
  Preserve asynchronous readiness, existing safe points and the ordering
  of `BeginDestroy`, `FinishDestroy` and native destruction. Do not add
  blocking waits to normal GC.
- [x] Exit with one documented registration boundary per supported path,
  tested rollback and no stale lookup entries, orphaned exports, double
  removal or resolution through a serial retired by slot release.

### Stage 4: Verify costs and cross-project compatibility

Requires the final registration decision. Follow the [build](../../../Agents/BuildAndRun.md)
and [native test](../../../Agents/Testing.md) workflows and reuse applicable results.

- [x] Run a full Editor build for the reflected root layout and generated
  ABI shared by Engine, Sandbox and RoadWeaver. Validate a Game consumer
  for conditional layout and cooked loading. Select additional native
  targets from the Stage 0 caller inventory. A non-test build alone cannot
  exercise constructor failure or slot reuse.
- [x] Run the contract tests and repeat matched allocation and PIE workloads.
  Compare baseline, Stage 1 and final results. Report removed code paths,
  remaining exceptions, size, allocations, timing and any regression.
- [x] Update [reflection](../../../Runtime/ObjectSystem/ReflectionSystem.md) and
  [GC](../../../Runtime/ObjectSystem/GarbageCollection.md#safe-point-and-lifetime-contract)
  documentation for the resulting contracts. Close only after every
  selected path passes and every remaining allocation delta is explained.

## Contract tests

| Area | Evidence required |
| --- | --- |
| Construction and identity | Extend `CoreObjectTests` around [ReflectionTypeTests.cpp](../../../../Engine/Tests/Native/CoreDObjectTests/Private/ReflectionTypeTests.cpp) and [ReflectionRegressionTests.cpp](../../../../Engine/Tests/Native/CoreDObjectTests/Private/ReflectionRegressionTests.cpp). Capture base, derived and post-init observations. Exercise named and unnamed creation, nested children, CDO, templates, bootstrap, generated objects and over-aligned virtual deletion. |
| Overwrite and failure | Extend `NamedOverwriteRunsDestructionAndKeepsTheRegisteredSlot`. Verify address, key and serial continuity on success, root preservation, child Outer, class indices and readiness polling. Reject incompatible classes and recursive overwrite. Inject native constructor failure after child creation and post-init failure separately for fresh and reused storage. Check both key and weak resolution across the retry boundaries below. |
| GC and indexing | Test rooted and unreachable graphs, delayed readiness, weak invalidation, exactly one destructor and no stale class, Outer or package entries. Exercise `CoreObjectReplacementTests` and `CoreTransactionContractTests` for replacement, undo and identity restoration. |
| Persistence and integration | Exercise `PackageLinkerContractTests`, `PackagePersistenceTests`, `WorldTests`, `EditorHostToolTests`, `SandboxGameplayTests` and affected RoadWeaver consumers. Cover save, reload, duplicate, failed PIE startup and repeated stop with GC. |

Follow the [name occupancy contract](../../../Runtime/ObjectSystem/GarbageCollection.md).
Native failure releases a reserved slot and retires its serial immediately.
Post-init failure keeps the registered ordinary object pending GC. Its handles
resolve to null while garbage. Compatible same-name reconstruction before
physical removal keeps the serial and restores resolution. After physical
removal even the same name and slot must leave old handles invalid.

## Measurement protocol

The [PIE allocation trace](WorldSceneAndPIELifecycle.md#memory-and-retirement)
observed six surviving allocations totaling 232 bytes per captured group
in MSVC Debug. This is a lead for attribution, not a universal byte budget.
The original ignored probes may be absent in another checkout.

1. In an isolated native fixture warm up class registration, names and
   allocator caches. Run fixed batches of 1,000 and 10,000 fresh objects
   with reusable names across collected batches. Run named overwrite and
   a representative container-bearing subclass separately. Drop roots,
   drain normal GC and compare live slots and allocation stacks at matching
   boundaries. Separate retained registry capacity from unreachable storage.
2. Record revision, preset, compiler, allocator, object counts, warm-up,
   GC cadence, sample count and raw log paths under ignored `Build/`.
   Count constructor entries and surviving allocations by stack in a
   diagnostic run. Time uninstrumented creation and teardown separately
   over repeated batches, reporting median and spread.
3. Use the isolated fixture for allocation attribution and mounted and
   partition PIE for integration. If the
   original probes are absent, reconstruct the workload from the linked
   plan and capture a fresh paired baseline. Keep World and renderer
   revisions fixed across comparisons. Do not subtract unexplained growth.

## Stage 0 findings

### Registration decision

UE 5.8 preserves the old index and serial in `StaticAllocateObject` and
publishes through `UObjectBase::AddObject` before the class constructor.
The default placement macro can then rely on the preinstalled header.
Durin already passes resolved identity to the native constructor. Preserve
UE's continuity on compatible replacement without copying its early
publication or `NoInit` strategy. No audited constructor required self lookup.
In UE's GC purge, index release precedes native destruction. In Durin keep
that responsibility in `FDObjectArray::DeleteObject`, including original
alignment on a derived-to-base overwrite.

| Boundary | Legal access and visibility for an ordinary live object | Ownership and nested work |
| --- | --- | --- |
| Fresh allocation or detached overwrite | Address only. No self lookup, class enumeration, key or weak resolution. During overwrite the old slot is reserved and empty. | Allocator owns storage. Overwrite finishes the old lifetime and reserves the name first. No child creation here. |
| Base initialization and derived body | Read initializer inputs, then initialized members. The derived body sees resolved identity and purpose flags. No registry entry for self. | A live parent can create children that finish registration first. On throw, unwind members, detach children by address, mark their graphs, release any slot and free storage once. |
| Array insertion | Restore retained root flag first. Slot, address, Outer and class indexes now support lookup and handles. Query scope still filters templates and private graphs. | `FDObjectArray::Add` owns indexes. No user callback or child creation between index writes. |
| Export admission and post-init | Eligible direct asset children join the package list before the hook. Registered identity and nested creation are available in the hook. | `AddObject` handles admission. Hook failure marks the hierarchy for normal GC. No inline GC. |
| Garbage, destruction and reuse | Pending kill hides public handles and live enumeration. Garbage can still occupy a name. Physical release advances the serial. | GC routes Begin, readiness and Finish before array deletion. Overwrite polls readiness synchronously and detaches without releasing on success. No new children during teardown. |

### Caller inventory and deletion list

- Searched Engine, plugins, tests, DHT, Sandbox and RoadWeaver. Local Win64
  Editor and Game generated headers contained 409 initializer calls (385
  Engine including plugins, 10 Sandbox, 14 RoadWeaver, including repeated
  profiles) and zero default calls. DHT's `_constructor_mode` selects
  `TClass()` for an explicit default constructor. Neither `DObject()` nor
  the empty thread-local `FObjectInitializer::Get()` supplies request identity.
  Recheck generated outputs before removing stores if this mode appears.
  All inspected `GetObj()` uses were placement destinations. No read through
  `Obj` before base construction was found in custom thunks or initializers.
- Typed and dynamic creation converge in `StaticConstructObject`. The editor
  creates its transactor in `DEditorEngine`. `AActor::CreateDefaultComponent`
  propagates purpose or selects default subobject under a CDO. CDO creation
  in `Object.cpp` uses the class as Outer. Generated actor components select
  `Generated`. Asset linker loading reuses compatible default children or
  constructs with `AssetLoad`. Archive duplication uses `Duplication`.
  Other direct callers include scene import, StudioCubeGenerate and native
  object and asset test helpers. Root packages use explicit names and null
  Outer. Neither project adds a separate allocation path.
- Stage 1 removes the preliminary placement, allocator Outer and name
  parameters and three-argument constructor. Use an initializer with Class
  and Name for the six stack objects and `FCopyObject` in the snapshot tests,
  the stack object in reflected property views and the property view helper.
  Keep native default and flag-only construction.
- Prefer retaining the hierarchy at Stage 2. The root is registered manually with
  null reflected super in `DObject::GetPrivateStaticClass`. Static metadata
  starts with flags via `DType` and receives class and name only in
  `DeferredRegister`, then a C++ package Outer. Intrinsic types can acquire
  the Core package later. There is no shared resolved identity at that point.
  The normal path's equal-Outer setter returns early and its name store
  repeats the initializer. Candidates are that call and the ordinary name
  assignment, with an explicit bootstrap name write before insertion.
- Keep transaction inheritance, purpose-to-template/transient flags, retained
  roots and GC state transitions. Rename and reparent maintain indexes and
  caches. Package preparation, publication, retirement and restoration change
  names or exports. Transient changes and transaction restore affect admission.
  These writes cannot be folded into initialization.

### Stage 0 baseline

Windows x64, `Win64-Debug-DurinEditor`, MSVC 19.44.35228.0, debug CRT
normal blocks. Local ignored `Build/Construction0/` holds `callers.txt`,
`ctors.txt`, `macros.txt`, `probe.inl`, `pie.cpp`, logs, CSVs, stack dumps
and `summary.py`. Run the script from that directory. For a matched run,
include the probe at the end of `ReflectionRegressionTests.cpp` temporarily
and select `FCoreDObjectReflectionRegressionTests.StageZeroBatches`.
Redirect the probe output paths for another checkout. Keep the original CSVs.

Use 100 strongly held parents, 100 reusable names per full parent, one warm
batch per row, five timed batches (0–4) and one separate 1,000-object CRT
stack capture (5). Children have no external roots. Collect with Standalone
after each batch. All returned to 176 slots. Precreate overwrite occupants
outside the timer and before tracing. The vector subclass owns eight ints.
Root and subclass size/alignment in bytes were 216/8 and 248/8.

| Batch | Creation ms, median [min–max] | GC ms, median [min–max] |
| --- | --- | --- |
| Fresh 1,000 | 6.071 [4.089–7.589] | 5.073 [4.761–7.319] |
| Fresh 10,000 | 64.106 [54.263–78.101] | 78.069 [70.015–78.658] |
| Overwrite 1,000 | 6.522 [5.212–7.704] | 5.024 [4.925–7.245] |
| Overwrite 10,000 | 79.802 [71.317–98.179] | 92.709 [74.474–95.697] |
| Vector 1,000 | 5.538 [4.635–6.375] | 6.700 [5.455–7.931] |
| Vector 10,000 | 90.509 [68.546–98.313] | 109.308 [79.944–117.906] |

Counting the single loaded-version vector proxy per constructor stack gave
1,000 preliminary and 1,000 final entries for fresh and vector, zero preliminary
and 1,000 final for overwrite. In `fresh.txt` and `vector.txt` each preliminary
constructor left two 16-byte vector proxies and four Cook map blocks
(16, 16, 40, 128). No final constructor group survived. `overwrite.txt`
had zero such survivors. Gross batch deltas in `batches.csv` include fresh
overwrite seeds and logging. Warm medians were 232,840 and 2,320,840 bytes
including 840 bytes beyond the object groups. One 10,000 overwrite sample
had an additional 256 bytes of unattributed growth. Keep it in comparisons.

For PIE use the temporary `LevelAssetEditorTests.cpp` fixture in `pie.cpp`
with the current World-owned scenes and test renderer. Select
`FLevelMapLifecycleTests.StageZeroPIE`, unset `PIE0_PARTITION` for
`child.csv` and set it to 1 for `cells.csv`. Discard iteration -1.
Five start, stop, failed-start and GC cycles per workload passed.
Median normal-block growth
per cycle was 98,440 and 105,400 bytes. Treat these as whole-workload
observations. Retake paired measurements if scene or renderer inputs change.

After restoring the source files, `CoreObjectTests`,
`CorePropertyValueSnapshotTests`, `EditorPropertyTests` and
`EditorHostToolTests` passed together (`tests.log`). New regression cases
exercise constructor visibility, nested failure, same-name retry and key
and weak resolution before and after GC. Broader gates remain in Stage 4.

## Stage 1 results

Tested the Stage 1 diff on `bc7bd713e` using the Stage 0 Windows preset,
compiler, CRT and workloads. Allocation now takes only size and alignment.
Fresh and reused storage enter the same class constructor once. Stack
fixtures use explicit initializers and remain unregistered. Original
alignment, child rollback and post-init garbage handling stay with their
existing owners. Root and vector fixture sizes and alignments were unchanged.

Local `Build/Construction1/` holds the first run and `repeat/` the final
run after simplifying class checks. Both used the original probes with
only output paths changed. Before the later whole-target runs,
`Construction1/verify.py` checked probe equality, stack counts, slot counts
and all 30 paired timed samples per run against Stage 0. See `verify.txt`
and the evidence correction below.

| 1,000 requests, diagnostic run | Preliminary entries before → after | Final entries | Surviving constructor blocks before → after |
| --- | --- | --- | --- |
| Fresh | 1,000 → 0 | 1,000 | 6,000 → 0 |
| Vector | 1,000 → 0 | 1,000 | 6,000 → 0 |
| Overwrite after seeding | 0 → 0 | 1,000 | 0 → 0 |

The two vector proxies and four Cook cache blocks disappeared from the
survivor stacks. Each timed batch returned to 176 slots and retained exactly
6 fewer blocks and 232 fewer bytes per fresh object, including seeds in the
gross overwrite measurement. Median growth dropped from 232,840 to 840 bytes
at 1,000 and from 2,320,840 to 840 at 10,000. Remaining warm blocks came
from GC logging. A separate capture of 10,000-object overwrite iteration 2
(`logger.inl`, `logger.txt`) traced the extra 256 bytes to the log deque
growing its map to 512 bytes in `FLogger::FImpl::Enqueue`. Both stages
showed the same increase.

Mounted and partition PIE both passed. Median post-GC growth per cycle fell
from 98,440 and 105,400 bytes respectively to 1,696 each. The differences
equal 417 and 447 groups of 232 bytes. Timing varied across runs.
No stable speedup is claimed.

After restoring the source files, `CoreObjectTests`,
`CorePropertyValueSnapshotTests`, `EditorPropertyTests`, `EditorHostToolTests`,
`SandboxGameplayTests` and `RoadGraphContractTests` passed together
(`Build/Construction1/tests.log`). Added coverage for recursive overwrite
rejection and repeated over-aligned derived-to-base reuse through GC.

**Evidence correction from Stage 2.** Restoring saved files preserved older
timestamps. Some whole-target runs reused instrumented binaries and replaced
Stage 0's `child.csv` and Stage 1's `repeat/child.csv`, `repeat/batches.csv`
and associated stacks. The original summaries survive. Do not use those
replaced samples to reproduce historical timings. Stage 1's first run and
Stage 0's isolated batches remain intact. Use them for allocation comparisons.
For future probes, restore the source with a fresh modification time and
verify test discovery excludes both probe cases before running whole targets.

## Stage 2 results

**Keep DObject as the native and reflected root.** UE 5.8 needs a separate
`UObjectBase` to install identity and publish a slot before invoking the
class constructor. Its deferred path also sets a package Outer before
insertion. Durin's ordinary constructor already consumes all resolved inputs.
Flag-only `DType` bootstrap learns class and name later, and C++ package
attachment can require indexed reparenting after insertion. Extracting a
base would move fields without eliminating any initialization on either path.

- `StaticConstructObject` builds one immutable initializer. The constructor
  supplies name and Outer before derived code or nested creation. Only
  overwrite restores retained flags. Registration consumes existing identity
  for both ordinary objects and directly constructed `DFunction` metadata.
- `DeferredRegister` assigns class and name before insertion. Root package
  validation checks the parsed path for collisions without replacing the
  supplied `FName`. Package publication, rename, reparent and export policy
  remain separate operations.
- Inspected 409 Win64 project and plugin constructor macros plus six generated
  test macros. All pass the initializer. The fixture emits the `DObject`
  super link, native size and alignment, 32-bit property offsets and placement
  constructor. No reflected field or inheritance change was required.
- On `ffeaaf6f0` plus this diff, the Stage 0 isolated probe matched all
  30 timed allocation deltas from Stage 1. With 176 retained slots, the
  Stage 1 first run and Stage 2 had identical non-logger allocation counts
  and size distributions for fresh, overwrite and vector batches. No
  constructor blocks survived. Root and vector size/alignment stayed at
  216/8 and 248/8 bytes. See local `Build/Construction2/` files `probe.log`,
  `batches.csv`, `verify.txt`, `matched.txt`, `construct.txt` and `macros.txt`.
- `Win64-Debug-DurinEditor` passed all ten targets in `tests.log`:
  `CoreObjectTests`, `CoreObjectReplacementTests`, `CoreTransactionContractTests`,
  `CorePropertyValueSnapshotTests`, `PackageLinkerContractTests`,
  `PackagePersistenceTests`, `EditorPropertyTests`, `EditorHostToolTests`,
  `SandboxGameplayTests` and `RoadGraphContractTests`. The build recompiled
  both probe host sources. Test discovery and both executables excluded
  the temporary cases. New tests cover generated child flags and identity,
  literal package suffixes, function lookup and reflected root layout.
  Existing coverage passed for deferred names, CDOs, default subobjects,
  rename, reparenting, export admission and over-aligned virtual deletion.

## Stage 3 results

Retain [registration after native construction](../../../Runtime/ObjectSystem/GarbageCollection.md#object-initialization)
and the [metadata boundaries](../../../Runtime/ObjectSystem/ReflectionSystem.md#runtime-type-data).
UE 5.8 allocates an index and hashes the object in `UObjectBase::AddObject`
before invoking the class constructor. The Stage 0 callers only need local
identity and nested creation. Earlier lookup would expose unfinished objects
and require rollback of their own indexes on native exceptions. No caller
justified that change.

UE's overwrite waits for readiness, while its GC retries deferred objects
and releases indices before native destruction. Durin now shares the Begin
and ready-to-Finish transitions while keeping the two scheduling policies
separate. [GC](../../../Runtime/ObjectSystem/GarbageCollection.md#sweep-and-destruction)
no longer polls after Finish or removes exports a second time at deletion.
The array owns original alignment across overwrites and clears it on slot
release. Failed construction and final deletion of overwritten storage share
raw deallocation. Ordinary virtual deletion and live post-init rollback stay
distinct.

On `9989ccbf0` plus the Stage 3 diff, `Win64-Debug-DurinEditor` passed
`CoreObjectTests`, `CoreObjectReplacementTests`, `CoreTransactionContractTests`,
`PackageLinkerContractTests`, `PackagePersistenceTests`, `WorldTests`,
`AssetCompilingManagerTests`, `TextureTests`, `EditorHostToolTests`,
`SandboxGameplayTests` and `RoadGraphContractTests` together. Coverage includes
bounded retries, exact readiness counts, export removal and virtual deletion
after slot recycling. The final test-only addition exercised post-init failure,
native retry failure and successful reuse in one asset package. The full
`CoreObjectTests` target passed again. Logs are in `Build/Construction3/tests.log`
and `Build/Construction3/core.log`.

## Stage 4 results

On `fb4a6bba0`, the full `Win64-Debug-DurinEditor` build passed for Engine,
Sandbox and RoadWeaver. All five `Win64-Debug-DurinGame` targets passed
(`CoreObjectTests`, `AssetRuntimeLifecycleTests`, `CookedMeshLoadingTests`,
`SandboxGameplayTests`, `RoadGraphContractTests`), including cold cooked
loading and shutdown with pending mesh reads. This covers native Game
consumers. Packaging was outside this gate.

After removing the probes, both fixture translation units rebuilt and all
15 Editor targets passed together. These were the 11 Stage 3 targets plus
`RoadEditorIntegrationTests`, `RoadSceneIntegrationTests`, `EditorPropertyTests`
and `CorePropertyValueSnapshotTests`. Neither binary retained a probe test.
The [Stage 3 contracts](#stage-3-results) in the reflection and GC guides
still apply. No additional runtime changes were needed.

### Allocation comparison

Used the [Stage 0 protocol](#stage-0-baseline) with identical probes except
for output paths, unchanged World and renderer sources, and the same MSVC
Debug CRT. Used the original Stage 0 `summary.txt` for mounted PIE and the
first Stage 1 run due to the [evidence correction](#stage-1-results).

| Measurement | Stage 0 | Stage 1 | Final |
| --- | ---: | ---: | ---: |
| Fresh construction allocations / bytes, 1,000 | 14,150 / 746,720 | 8,150 / 514,720 | 8,150 / 514,720 |
| Vector construction allocations / bytes, 1,000 | 16,170 / 852,510 | 10,170 / 620,510 | 10,170 / 620,510 |
| Overwrite after seeding, allocations / bytes, 1,000 | 7,000 / 264,000 | 7,000 / 264,000 | 7,000 / 264,000 |
| Surviving constructor blocks per 1,000 fresh or vector | 6,000 | 0 | 0 |
| Median batch growth after GC, 1,000 (bytes) | 232,840 | 840 | 840 |
| Median batch growth after GC, 10,000 (bytes) | 2,320,840 | 840 | 840 |
| Median mounted PIE growth per cycle (bytes) | 98,440 | 1,696 | 1,696 |
| Median partition PIE growth per cycle (bytes) | 105,400 | 1,696 | 1,696 |

The first three rows count allocations under `StaticConstructObject`.
Stage 1 and final size histograms matched. Each final trace recorded 1,000
class constructions and no preliminary construction. Removing duplicate
identity writes and redundant teardown left size/alignment unchanged at
216/8 for `DObject` and 248/8 for the vector fixture. All 30 timed batches
returned to 176 slots. Each saved six blocks and 232 bytes per fresh object
including overwrite seeds. The ten GC logging blocks and occasional 256-byte
deque increase matched [Stage 1](#stage-1-results).

Mounted PIE peaked at 176 primitives (80 editor + 96 play), partition at 96
(64 + 32). Both returned from two scenes to one and restored editor counts
after stop and failed startup. Savings equal 417 and 447 groups of 232 bytes.
Separate final stack captures for cycles 3 and 4 traced 1,632 bytes to log
records and 64 to the failed-start error string released before the next
cycle. Other live replacements offset prior storage. Cycle 3 added 128
bytes when the log deque map grew to 256 bytes. These are whole-cycle
heap deltas measured before the error string leaves scope.

### Timing comparison

Milliseconds, five-sample medians. Object pairs give creation / GC.
PIE rows give start / stop / failed start / GC.

| Workload | Stage 0 | Stage 1 | Final |
| --- | --- | --- | --- |
| Fresh 10,000 | 64.106 / 78.069 | 94.228 / 186.494 | 61.306 / 95.456 |
| Overwrite 10,000 | 79.802 / 92.709 | 138.820 / 186.937 | 111.576 / 108.150 |
| Vector 10,000 | 90.509 / 109.308 | 120.778 / 213.314 | 86.626 / 139.360 |
| Mounted PIE | 76.240 / 5.937 / 84.589 / 12.535 | 47.907 / 2.394 / 52.382 / 6.157 | 58.124 / 4.167 / 66.231 / 8.884 |
| Partition PIE | 64.528 / 3.149 / 74.306 / 7.419 | 47.452 / 1.322 / 49.082 / 4.954 | 63.200 / 2.135 / 74.227 / 7.967 |

The first final run was slower than Stage 0 for 10,000 overwrites and all
three 10,000-object collections. Overwrite creation ranged from 102.831
to 116.341 ms versus 71.317 to 98.179 ms at baseline. A separate final
process reproduced all allocation deltas but reversed the timing difference.
Fresh, overwrite and vector medians were 44.138 / 65.363, 67.079 / 69.416
and 51.689 / 73.803 ms respectively. Overwrite creation ranged from 61.511
to 70.915 ms. These Debug runs establish no stable timing trend.

Local ignored `Build/Construction4/` contains `editor.log`, `game.log`,
`tests.log`, the probes, CSVs and traces. Run `Construction4/verify.py`
and `Construction4/compare.py` from `Build/` with the historical captures.
`comparison.csv` reports median/min/max for both batch sizes and PIE.
`repeat/` holds the independent object run and `diag3/` and `diagnostic/`
hold the two untimed PIE stack captures.

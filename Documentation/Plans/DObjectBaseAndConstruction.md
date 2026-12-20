# DObjectBase and Object Construction Plan

Summary: Give Durin objects one identity initialization path, remove redundant construction and keep registration and destruction ownership explicit.

Last reviewed: 2026-12-20

Status: Active
Completed:

## Current Status

Planning only. Start with Stage 0. Source observations use Durin `e26d72d8b`
and local UE 5.8. No runtime changes or new measurements accompany this plan.
Record the actual starting revision in the implementation checkout. This work
can ship independently of [World and PIE](WorldSceneAndPIELifecycle.md).
Use PIE as an integration workload. Leave World, scene and editor retirement
policy to their owners.

## Goal

Construct one complete object per successful request. Introduce a small
native `DObjectBase` to initialize identity once and share it across ordinary
construction and bootstrap. Keep `DObject` as the reflected root, public
object type and owner of higher-level behavior. A caller should be able to
tell when storage exists, when identity is valid, when lookup succeeds and
who destroys the object on each failure path.

### Source comparison and decisions

UE paths are relative to `D:/Programs/UE_5.8/Engine/Source/Runtime/CoreUObject`.
Follow symbols if the local version differs.

| Boundary | UE 5.8 reference | Durin decision |
| --- | --- | --- |
| Allocation | `Private/UObject/UObjectGlobals.cpp`, `StaticAllocateObject` constructs a lightweight `UObjectBase`. `StaticConstructObject_Internal` invokes the class constructor. | [DObjectGlobals.cpp](../../Engine/Source/Runtime/CoreDObject/Private/DObject/DObjectGlobals.cpp) constructs a complete temporary `DObject` only for fresh storage. Named overwrite destroys the old object and proceeds directly to the class constructor. Converge on one placement construction. |
| Identity | `Private/UObject/UObjectBase.cpp`, `UObjectBase::UObjectBase` calls `AddObject`. `Public/UObject/UObjectBase.h` uses `NoInit` for fields established before the class constructor. | [Object.cpp](../../Engine/Source/Runtime/CoreDObject/Private/DObject/Object.cpp) already initializes identity from `FObjectInitializer`. Prefer an ordinary native base constructor in the same C++ lifetime. Avoid reading header bytes left by an ended lifetime. |
| Publication | Inspect UE `UObjectBase::AddObject`, `FUObjectArray` and `Public/UObject/ObjectMacros.h` together to see what exists during construction. | [ObjectMacros.h](../../Engine/Source/Runtime/CoreDObject/Public/DObject/ObjectMacros.h) constructs the requested class. Durin then adds it to the array and eligible package exports before `PostInitProperties`. Preserve this order through Stage 2. Decide early visibility separately. |
| Destruction | Trace `UObjectBase::~UObjectBase` and UE `Private/UObject/GarbageCollection.cpp` through final deletion. | [ObjectLifecycle.cpp](../../Engine/Source/Runtime/CoreDObject/Private/DObject/ObjectLifecycle.cpp) owns GC routing. [DObjectArray.cpp](../../Engine/Source/Runtime/CoreDObject/Private/DObject/DObjectArray.cpp) owns slot identity, indices and serial reuse. Keep one owner for each operation. A base destructor must never repeat registry removal or virtual teardown. |

### Minimal design

- Move the single copies of name, class, Outer, object flags and internal
  flags from [Object.h](../../Engine/Source/Runtime/CoreDObject/Public/DObject/Object.h)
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

- [ ] Read the [source comparison](#source-comparison-and-decisions) and
  [minimal design](#minimal-design). Trace fresh allocation, named
  overwrite, class bootstrap and deferred registration, CDO and default
  subobjects, generated objects, package loading and duplication. Include
  direct native and stack test objects that bypass `NewObject`. Search the
  source, plugins, tests and code generators of all workspace projects.
- [ ] Record a compact matrix for allocation, base and derived constructor,
  array insertion, export registration, post-init and destruction. For each
  boundary identify legal reads, lookup by name, class enumeration, key and
  weak resolution, child creation and cleanup owner. Inspect initializer
  expressions and custom class constructors for reads through
  `ObjectInitializer.Obj` before the base lifetime begins. Distinguish using
  an address as a placement target or index key from dereferencing it.
- [ ] Classify all writes to name, Outer, class, flags and purpose. Identify
  which are duplicate stores and which perform package, hierarchy or cache
  updates. Record whether any real constructor needs registry visibility.
  Choose the smallest base that removes duplicate work. Record the decision
  before changing registration order.
- [ ] Establish the [measurement protocol](#measurement-protocol) and
  [contract tests](#contract-tests) below. Exit with a caller inventory,
  reproducible baseline and deletion list. Keep temporary probes out of
  shipping code.

### Stage 1: Construct the complete object once

Requires the Stage 0 pre-lifetime read audit. Isolate this fix so it can
be measured and reviewed independently of the class layout change.

- [ ] Reduce `StaticAllocateObject` to correctly sized and aligned storage.
  Remove the preliminary placement construction, unused parameters and the
  three-argument `DObject` constructor after migrating any genuine callers.
  Use the existing initializer and class constructor for both storage paths.
  Preserve the original allocation alignment when overwriting with a base type.
- [ ] Preserve the current registration boundary. A throwing constructor
  leaves raw storage and possibly registered children. Retire those children
  without calling methods on a dead Outer, release any reserved slot and
  free storage once. A post-init exception leaves a constructed registered
  object for ordinary garbage processing. Keep these paths distinct.
- [ ] Run focused construction, overwrite and failure tests. Repeat the
  allocation probe. Exit when the provisional container allocation stacks
  disappear, surviving allocations are accounted for and each request has
  one complete construction attempt. Do not credit this saving to Stage 2.

### Stage 2: Centralize object identity in DObjectBase

Requires Stage 1 and its passing lifetime tests.

- [ ] Extract the minimal base described above. Initialize identity from
  the existing initializer before derived constructor code runs. Keep static
  bootstrap and flag-only native construction valid. Verify inherited
  transactional flags and template, transient and generated purposes.
- [ ] Remove proven duplicate assignments. In particular, test whether
  `SetOuterPrivate(Params.Outer)` only repeats the constructor and whether
  `AddObject(Name, ReusedSlot)` can consume the established name. Handle the
  late name assignment in `DeferredRegister` explicitly. Preserve real
  reparenting checks, rename notifications and top-level asset admission.
- [ ] Verify DHT still treats `DObject` as the root. Inspect generated
  superclass links, class size and alignment, property offsets, placement
  constructor calls and virtual deletion across module boundaries. Measure
  `sizeof` and `alignof` for the root and representative subclasses.
- [ ] Exit with one identity representation, no additional heap allocation,
  no duplicate reflected fields and passing construction and reflection
  tests. Account for any layout growth. If extraction only adds forwarding
  layers, record the evidence and revise the design before expanding it.

### Stage 3: Resolve registration timing and simplify teardown

Requires Stage 2. Default to publication after successful native construction.

- [ ] Compare the Stage 0 visibility matrix with UE. If no consumer needs
  earlier lookup, retain the existing order, document why and close this
  decision without adding a second registration path.
- [ ] Only move registration earlier for a demonstrated constructor use
  that removes more special handling than it creates. First prove safe
  access during partial construction, nested creation, recursive same-name
  rejection, exception rollback and GC exclusion. Keep package callbacks
  and virtual calls away from incomplete objects. Reject a design requiring
  a shadow registry, duplicate publication or widespread readiness checks.
- [ ] Audit slot detach, reuse and release alongside ordinary GC. Remove
  duplicate cleanup only when the same owner has the same live state.
  Preserve asynchronous readiness, existing safe points and the ordering
  of `BeginDestroy`, `FinishDestroy` and native destruction. Do not add
  blocking waits to normal GC.
- [ ] Exit with one documented registration boundary per supported path,
  tested rollback and no stale lookup entries, orphaned exports, double
  removal or resurrection through an old serial.

### Stage 4: Verify costs and cross-project compatibility

Requires the final registration decision. Follow the [build](../Agents/BuildAndRun.md)
and [native test](../Agents/Testing.md) workflows and reuse applicable results.

- [ ] Run a full Editor build for the reflected root layout and generated
  ABI shared by Engine, Sandbox and RoadWeaver. Validate a Game consumer
  for conditional layout and cooked loading. Select additional native
  targets from the Stage 0 caller inventory. A non-test build alone cannot
  exercise constructor failure or slot reuse.
- [ ] Run the contract tests and repeat matched allocation and PIE workloads.
  Compare baseline, Stage 1 and final results. Report removed code paths,
  remaining exceptions, size, allocations, timing and any regression.
- [ ] Update [reflection](../Runtime/ObjectSystem/ReflectionSystem.md) and
  [GC](../Runtime/ObjectSystem/GarbageCollection.md#safe-point-and-lifetime-contract)
  documentation for the resulting contracts. Close only after every
  selected path passes and every remaining allocation delta is explained.

## Contract tests

| Area | Evidence required |
| --- | --- |
| Construction and identity | Extend `CoreObjectTests` around [ReflectionTypeTests.cpp](../../Engine/Tests/Native/CoreDObjectTests/Private/ReflectionTypeTests.cpp) and [ReflectionRegressionTests.cpp](../../Engine/Tests/Native/CoreDObjectTests/Private/ReflectionRegressionTests.cpp). Capture base, derived and post-init observations. Exercise named and unnamed creation, nested children, CDO, templates, bootstrap, generated objects and over-aligned virtual deletion. |
| Overwrite and failure | Extend `NamedOverwriteRunsDestructionAndKeepsTheRegisteredSlot`. Verify address, key and serial continuity on success, root preservation, child Outer, class indices and readiness polling. Reject incompatible classes and recursive overwrite. Inject native constructor failure after child creation and post-init failure separately for fresh and reused storage. Verify old keys expire after failed reuse, cleanup and subsequent slot recycling. |
| GC and indexing | Test rooted and unreachable graphs, delayed readiness, weak invalidation, exactly one destructor and no stale class, Outer or package entries. Exercise `CoreObjectReplacementTests` and `CoreTransactionContractTests` for replacement, undo and identity restoration. |
| Persistence and integration | Exercise `PackageLinkerContractTests`, `PackagePersistenceTests`, `WorldTests`, `EditorHostToolTests`, `SandboxGameplayTests` and affected RoadWeaver consumers. Cover save, reload, duplicate, failed PIE startup and repeated stop with GC. |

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
3. Repeat the mounted and partition PIE workloads where available. If the
   original probes are absent, reconstruct the workload from the linked
   plan and capture a fresh paired baseline. Keep World and renderer
   revisions fixed across comparisons. Do not subtract unexplained growth.

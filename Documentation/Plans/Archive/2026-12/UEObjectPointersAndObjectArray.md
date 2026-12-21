# UE Object Pointers and Object Array Plan

Summary: Align local hard references and material proxy retirement with UE 5.8 so Uniform evaluation can read textures without an object array lookup or lock.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

All five stages passed on 2026-12-20. The tested source and fixtures match
`ef0efa1b6` (Win64 Debug, MSVC, Vulkan, Tracy enabled). Only documentation
changed afterward. Editor all and SandboxGameReceipt built successfully.
Reports under `Build/` contain no failed or skipped registrations.

| Check | Evidence |
| --- | --- |
| 24 threaded Editor targets across Engine, Sandbox and RoadWeaver | `ObjectPointersFinal.xml` |
| Nine inline RHI targets including material draws, texture lifecycle and package reload | `ObjectPointersFinalInline.xml` |
| Bounded tick exit through normal shutdown | `ObjectPointersFinalStartup.xml` |
| Threaded MaterialCookGameDrawTests and CookedWaterBodiesDemoVulkanTests | `ObjectPointersFinalGame.xml` |

MaterialCookTests exported a new `DURIN_MATERIAL_GAME_CORPUS_DIR` under
`Build/ObjectPointerFinalCorpus`. Sandbox Cook added
`/Game/Levels/WaterBodiesDemo` with incremental cooking disabled, publishing
15 packages with zero hits to `Build/ObjectPointersFinalCook` for
`DURIN_WATER_DEMO_COOK_DIR`. Set `DURIN_RHI_EXECUTION` to `threaded` or
`inline` as listed above. Metal and other platforms were not exercised.

Inspection confirmed that resolved reads and Uniform texture access bypass
the registry. Texture destruction scans existing render resources and
deferred proxies. This avoids another registry and moves work to teardown.
No performance comparison was run.

The next step is [texture sampler Stage 4](UETextureSamplersAndMaterialUniformUpdates.md#stage-4-select-sampler-sources-and-migrate-content).
That plan owns sampler selection, import and content migration.

## Goal

Use UE 5.8's resolved local pointer model. Preserve reachability, replacement,
undo and package semantics. Keep remote handles, lazy loading and incremental
marking outside scope.

| Representation | Responsibility |
| --- | --- |
| `FObjectPtr` / `TObjectPtr<T>` | Store a direct pointer. GC traces references in enumerated storage. A copy outside that storage borrows the object. |
| `FWeakObjectPtr` / `FObjectKey` | Use index and serial for checked access and identity across slot reuse. |
| `TStrongObjectPtr<T>` | Keep an object alive when a caller needs independent GC ownership. |
| Material render proxy | Borrow textures until ordered replacement or retirement. Submitted draws retain the RHI references they need. |

### Contracts and abstractions to remove

- End implicit nulling of untraced hard references after purge. Borrowers
  must end access before deletion or use explicit weak identity or ownership.
- End arbitrary Uniform reevaluation through a retained, retired proxy.
  Keeping a proxy reference alive must never extend its right to read assets.
- Remove the index/serial hard handle, its registry operations, hard-pointer
  key shortcuts and the empty assignment hook in Stage 3. Avoid a second
  registry, pointer cache, render-owned GC roots or separate Uniform publisher.

Keep `FDObjectArray::Slots` as a vector. Direct reads bypass slots, and stable
slot addresses cannot keep objects alive. Chunking and concurrent slot reads
are outside this plan. Revisit storage separately only if a named consumer
needs stable slot addresses or concurrent growth. Preserve structural write
synchronization and existing slot reuse, reconstruction and indexing behavior.

## Implementation Stages

### Stage 0: Audit object identity and lifetime dependencies

- [x] Compare local UE 5.8 under `D:\Programs\UE_5.8\Engine\Source\Runtime`.
  Trace `CoreUObject/Public/UObject/{ObjectPtr,ObjectHandle,UObjectArray}.h`,
  `Private/UObject/{UObjectArray,WeakObjectPtr}.cpp` and GC elimination.
  Check how reference origin and elimination permission affect mixed references.
- [x] Trace `Engine/Private/Materials/MaterialInstanceSupport.h` and
  `MaterialInstance.cpp` through parameter updates, proxy release and deferred
  Uniform cancellation. Compare `MaterialUniformExpressions.cpp` and
  `Engine/Private/Texture.cpp` with Durin's release fence and retained draws.
- [x] Inventory handle, pointer, key, assignment hook, slot and lock users in
  Engine, Sandbox and RoadWeaver source, generated code and tests. Classify
  traced storage, temporary borrows, persistent identity and independent
  ownership. Identify callers relying on failed resolution after purge.
- [x] Record the last access and deletion order for forced garbage, same-name
  reconstruction, transaction snapshots, package reload and queued parameter
  copies. Identify how a live proxy learns that a texture alone is retiring.

Exit with a migration table naming each borrower, its owner, the event that
ends access and the test that proves it. Record justified UE differences.

### Migration audit

UE 5.8 uses a pointer in the local eager configuration, serial checks in
WeakObjectPtr.cpp and locked array mutation in UObjectArray.cpp. Its GC
`MayKill` considers origin and permission per edge. Durin has synchronous
marking and explicit garbage, so use collector permission per edge and
retain every object reached through a protected edge. Outer remains a
structural link. No caller needs to retain a slot address across growth.

| Storage and owner | End of access or migration | Verification |
| --- | --- | --- |
| GC schema, parameter buffers and native owners | Write cleared temporary values back before sweep, including Engine manager, subsystems and material collections. DHT rejects direct object map keys. Never mutate const keys in place. | CoreObjectTests, mixed protected and writable edges |
| Sandbox pawn and defaults, RoadWeaver actor and scene fixtures | Reflected fields follow the same schema. Generated accessors have no handle API dependency. | Project builds and scene tests |
| Undo history and snapshots | Protect transaction edges until eviction. Capture live parent and collision keys before edits. | Transaction replay and retained garbage tests |
| Actor ranges, editor notification targets and duplicate roots | Resolve weak candidates and exact root keys after callbacks. Reuse prepared strong owners until publication. | WorldTests and LevelMutationTests |
| Physics user IDs, slot reuse and static mesh replacement tests | Pack key identity, reject old generations on reuse. Same-address reconstruction preserves identity. | Physics and replacement tests |
| Package loader and replacement participants | Commit fixups before old graph retirement. Rollback leaves old graph usable. | Persistence and reload tests |
| Material parameters and queued proxy updates | A texture can retire while its owner survives. Clear matching render parameters before its release fence. Cancel deferred work on owner teardown even with retained proxy references. | Blocked render and texture reload tests |
| Submitted draws and standalone owners | RHI references last through submission. Strong object owners release on reset. Neither permits post-retirement asset reads. | Vulkan draw and strong reference tests |

UE MaterialInstanceSupport.h stores texture pointers and MaterialInstance.cpp
cancels pending cache work on release. Uniform expressions read the current
resource. Durin's final proxy reference may outlive owner destruction, and
texture discovery excludes garbage, so final reference release and a late
game-thread dependency query are both insufficient.

### Stage 1: Make reference elimination and replacement explicit

Depends on Stage 0. Keep checked handles available for diagnosis.

- [x] Clear eliminable references in reachable writable storage before
  deletion through the existing collector. Cover reflected properties,
  structs, containers and native collectors. Repair affected hashed keys.
- [x] Test a garbage object referenced by both a normal property and
  transaction history with elimination disabled. Verify the property value,
  retained object and undo behavior independently of traversal order.
- [x] Verify ordinary reachability, same-address reconstruction, incompatible
  replacement rejection, package graph commit and rollback, failed reload
  and transaction replay. Move identity-only consumers to keys or weak pointers.

Exit when tests observe cleared storage before slot detachment, protected
references remain usable and replacement preserves the intended identity.

### Stage 2: Retire material borrowers before texture deletion

Depends on Stage 1. Keep the existing locked texture lookup throughout this
stage. Test retirement while the old identity still resolves.

- [x] Use normal parameter updates to replace or clear borrowed textures on
  live proxies, including inherited and dynamic instances. Cover forced
  texture collection and package reload while the material remains alive.
- [x] Stop new publications for retiring proxies. Order proxy release and
  deferred Uniform cancellation on the render thread even when another
  reference retains the proxy. Prevent late updates from restoring old bindings.
- [x] Order the last asset read before deletion. A texture release fence
  covers only earlier commands. Verify submitted draws can finish with their
  RHI references and later work cannot access the retired asset.
- [x] Replace the post-purge reevaluation test with cancellation and rebinding
  tests. Block render progress during replacement and incremental purge,
  then resume and verify ordered release, safe progress and retained draws.

Exit when neither queued work nor retained proxies can read a deleted
texture, including when only the texture retires. A failed lookup or a
default texture after purge alone cannot establish this result.

### Stage 3: Use direct hard references and remove the material lock

Depends on Stage 2. Switch hard storage and the material reader together.

- [x] Migrate remaining unsafe copies first. Store `DObject*` in `FObjectPtr`
  and inline resolved reads. Remove the slot-based `FObjectHandle` struct.
  Keep a pointer alias only if a concrete interface still requires the name.
- [x] Delete `MakeObjectHandle()`, `ResolveObjectHandle()`,
  `FDObjectArray::MakeHandle()`, `Resolve(FObjectHandle)` and the no-op
  `ConditionallyMarkAsReachable()`. Preserve GC enumeration. Replace hard
  pointer `GetKey()` calls with explicit key construction from live objects
  on the game thread and remove those accessors.
- [x] Migrate equality, hashing, serializers, generated accessors and native
  consumers. Keep addresses out of packages, cooked data and stable hashes.
  Verify reflected and native round trips and stale weak identity rejection.
- [x] Read the current texture resource and sampler directly through
  `DTexture` during Uniform evaluation. Preserve external RHI references and
  typed defaults. Audit remaining readers, remove `LockObjectHandles()` and
  its paired writer acquisitions, and retain any independent registry synchronization.
- [x] Run the Editor all build for the foundational header and ABI change.

Exit when hard reads and Uniform texture access bypass the object array
and its lock, and Stage 1 and 2 guarantees hold with direct pointers.

### Stage 4: Verify integration and document the final model

Depends on Stage 3. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows and reuse applicable passing evidence.

- [x] Validate final affected consumers across all workspace projects.
  Cover CoreObjectTests, CoreObjectReplacementTests, CoreTransactionContractTests,
  package persistence and reload, MaterialRuntimeTests, MaterialRenderingVulkanTests
  and TextureCookIntegrationTests. Exercise threaded and inline rendering,
  bounded startup and shutdown, and fresh cooked Game material draws.
- [x] Inspect the final resolved access and Uniform paths. Record the tested
  revision, configurations, reports and untested platforms. Support any
  performance claim with comparable captures under the same workload.
- [x] Update [Garbage Collection](../../../Runtime/ObjectSystem/GarbageCollection.md),
  [Transactions](../../../Runtime/ObjectSystem/Transactions.md),
  [Texture System](../../../Runtime/Assets/Families/TextureSystem.md) and
  [Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md).
  Reconcile the sampler plan's status and document remaining UE differences.

Exit with verified consumer coverage and a clear handoff to sampler selection.

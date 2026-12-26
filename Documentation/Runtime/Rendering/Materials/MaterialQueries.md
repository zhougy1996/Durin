# Scoped Material and Component Queries

Summary: Define loaded material and component queries, batch cache ownership, result lifetimes, and notification reentrancy.

Modules: Engine, CoreDObject, MaterialEditor

Last reviewed: 2026-12-26

## Identity and authority

`DMaterialInstance::Parent` is authoritative. Engine maintains a derived,
non-owning parent-to-direct-children index keyed by generation-bearing object
keys. Native parent assignment, dynamic construction, loading/duplication,
reflected edits and history replay refresh the edge before dependent discovery.
Destruction removes the retiring owner's incoming edge after dependent invalidation.
Index entries do not retain objects or become GC roots. CoreDObject owns identity
and lifetime primitives, not material dependency semantics.

Package replacement prepares an index candidate with rewritten parent identities,
validates the source index revision, and swaps it during the same non-failing
commit as reflected reference replacement. Failed preparation or validation leaves
live edges unchanged. Isolated package graphs may have indexed edges, but query
result admission excludes them until publication.

`FObjectCacheContext` keeps batch-local result and adjacency snapshots over this
index. Its interface follows UE's public
[FObjectCacheContext](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Engine/FObjectCacheContext)
query model; the persistent inheritance index is a Durin implementation decision.
Direct reflected writes that bypass editing, loading or replacement notifications
must explicitly refresh bindings before dependency queries.

## Query and result ownership

Create `FObjectCacheContext` after canonical relationship mutations. Inheritance queries lazily snapshot only indexed nodes reached from the requested roots,
applying live, non-template and published-package admission. Later queries reuse
captured nodes. Inheritance discovery never snapshots the global object array and does not
visit unrelated material families. Construction without a query performs no discovery.

- `GetMaterialsAffectedByTexture(Texture)` builds one reverse lookup on its
  first use in a context. It enumerates live, published material interfaces
  and resolves active texture parameters from their accepted shader maps,
  including initialized preview configurations. Inherited parameters use
  the effective override on each interface. Subsequent texture queries
  share the table until discovery ends.
- `GetDirectMaterialChildren(Parent)` returns admitted material instances whose
  immediate parent is exactly Parent.
- `GetMaterialsAffectedByMaterials(Roots)` returns the admitted union of the
  roots and their descendants. `GetMaterialsAffectedByMaterial` is the
  single-root convenience form.
- Results exclude templates, private package graphs and pending destruction.
  Excluded intermediate ancestors remain traversable, preserving the canonical
  parent-walk semantics for valid descendants. Repeated roots and cycles are
  deduplicated; the separate property-resolution depth limit does not truncate
  dependency queries.
- Material inheritance results use object-key ordering. `TObjectCacheIterator<T>` owns its pointer
  array; another query cannot invalidate that array. Range iteration yields
  `T*` and skips recipients marked pending destruction before they are visited.
  Its pointers borrow lifetime from the producing context. Neither the range
  nor its pointers may outlive that context or enter deferred work.

The legacy `GetLoadedDirectMaterialChildren` and `GetLoadedMaterialDependents`
helpers construct a temporary context and return owned object-key snapshots.
Use explicit weak references for deferred access. Synchronous production loops
use the context's raw-pointer ranges.

## Component queries

Static mesh users, direct complex collision dependents and material users each
build their own index on first use. They query the
[object registry](../../ObjectSystem/GarbageCollection.md#object-registry-and-outer-index)
for static mesh components, static meshes and primitives respectively, including
derived classes. Later queries reuse the corresponding index. Component queries
do not guarantee iteration order.

- `GetStaticMeshComponents(Mesh)` includes unregistered components, including
  spline and instanced meshes. Collision consumers can update detached components.
  Render consumers check registration and recheck the current mesh when applying
  delayed work. Render state restoration retains generation-bearing keys only.
- `GetPrimitivesAffectedByMaterial(Material)` includes the material and its
  descendants, including dynamic instances. Registered primitives qualify with
  a scene proxy or a recorded component precache set. Structural batches use
  `GetPrimitivesUsingMaterials` with their already expanded closure, including
  explicit roots. Both paths return each matching primitive
  once, even when several slots match. `GetUsedMaterials` reports game-thread bindings.
  Mesh slots resolve overrides, asset defaults, then the engine fallback.
  Components with non-slot bindings such as water tiles report them directly.

The private `GetPrimitivesWithChangedBindings` query shares the mesh and
material traversal with these indexes. It runs synchronously during
reference elimination and compatible overwrite. An attached primitive
can still hold an old binding after an asset is marked garbage. This
query includes unpublished objects and deduplicates attached users in
the current callback. It never exports those results to live-only callers.

A cleared component reference affects that component. A changed mesh
affects its users. Material reconstruction matches direct assignments
reported by `GetUsedMaterials`, including inherited mesh defaults. Clearing
a parent or texture on a surviving material updates its proxy in place.
The [World](../Scene/SceneRepresentation.md#deferred-primitive-recreation)
schedules proxy recreation for the resulting components.

Start a fresh batch after changing mesh references, material bindings,
registration, or scene proxy membership.

## Lifetime and mutation boundaries

All discovery and raw-pointer consumption occur on the game thread, before the
next owner-established GC safe point. The context holds non-owning keys and borrowed pointers.
It does not prevent collection. Callbacks may request collection but must not
execute it or reenter frame scheduling. Retained keys must be resolved again
after a safe point; borrowed raw-pointer results must not cross that boundary.
Marking garbage is still allowed and invalidates access immediately.

Do not create new material relationships, reparent materials, or change result
admission while reusing a discovery context. It is a batch snapshot, not a live
view. A generation check cannot detect reparenting. If old relationships are
needed, capture them explicitly before the mutation and create a new context
for the resulting graph.

The outer update owner explicitly passes the context through compilation
invalidation, synchronous result admission, parameter-layer preparation and
render publication. An asynchronous completion pump shares its own context
across admitted results. Requests, worker results and retry queues never store
a context or its raw results; material async owners are weak references.

## External notifications and reentrancy

Complete internal updates before parameter notifications. Call `EndDiscovery()`
before invoking external listeners: subsequent queries on that context fail a
contract check, while prepared results retain lifetime protection until scope
exit. Sealing twice is harmless. Root notifications remain first, followed by
the prepared dependents in key order, excluding the root and retired recipients.

Callbacks may synchronously edit another material or reparent a descendant.
Such an edit creates a fresh context and finishes before its setter returns.
The outer batch finishes its already prepared notifications; it does not
rediscover or apply further internal updates using the old table. Thus a
reparented recipient can receive both its nested update notification and its
previously prepared outer notification. Subsequent batches see the new Parent.

This differs from UE's documented
[shared nested scope](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FObjectCacheContextScope),
which assumes no creation or dependency mutation during the scope. Durin has no
implicit thread-local cache and does not queue synchronous editor mutations.

## Validation

Function and parameter collection dependency queries filter live
`DMaterialInterface` instances, including derived types, by the dependency
predicate.

`FMaterialDependencyTests` checks the exact members and object-key order
specified by each fixture. Coverage includes overlapping roots, cycles, long
chains, parent edits, undo, reentrant edits and retirement before collection.
`FMaterialQualificationTests.ObjectQueryCacheCandidateCost` measures CPU time
for fresh and reused contexts as the number of unrelated live objects grows.
It checks the returned family against the fixture and imposes no latency
threshold. Run it separately through `DevTool` in qualification mode.

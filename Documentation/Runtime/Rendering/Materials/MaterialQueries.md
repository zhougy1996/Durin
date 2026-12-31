# Scoped Material and Component Queries

Summary: Define loaded material and component queries, index ownership and borrowed object lifetimes.

Modules: Engine, CoreDObject, MaterialEditor

Last reviewed: 2026-12-30

## Identity and authority

`DMaterialInstance::Parent` is authoritative. A query enumerates loaded
interfaces and follows their current parent links. Reparenting, undo and package
replacement take effect through the actual references. No permanent child
index or replacement transaction for derived edges is necessary.

`FObjectCacheContext` owns only scoped queries. It builds component and
texture indexes on demand. See UE's
[FObjectCacheContext](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Engine/FObjectCacheContext)
for the query model.

## Query and result ownership

Batch overlapping roots in one query to share the loaded-object scan.
A visited set terminates cyclic chains. During reference elimination the GC
listener also visits unpublished graphs and refreshes surviving proxies for
reachable objects that ordinary discovery excludes.

- `GetMaterialsAffectedByTexture(Texture)` builds one reverse lookup on its
  first use in a context. It enumerates live, published material interfaces
  and resolves active texture parameters from their accepted shader maps,
  including initialized preview configurations. Inherited parameters use
  the effective override on each interface. Subsequent texture queries
  share the table until discovery ends.
- `GetMaterialsAffectedByMaterials(Roots)` returns the admitted union of the
  roots and their descendants. `GetMaterialsAffectedByMaterial` is the
  single-root convenience form.
- Results exclude templates, private package graphs and pending destruction.
  Excluded intermediate ancestors remain traversable, preserving the canonical
  parent-walk semantics for valid descendants. Repeated roots and cycles are
  deduplicated. Inheritance queries reject cycles without imposing a fixed
  depth on valid parent chains.
- Queries return vectors of borrowed pointers in unspecified order. Consume
  them before changing relationships or retiring objects. Use weak references
  for deferred work and check validity again when the work runs.

Ordinary parameter edits use this closure to locate
existing dependent proxies. Only the edited interface publishes changed entries or a replacement
parameter table. The ordered render command borrows proxy addresses until retirement
and invalidates affected feature-level caches. It never carries the query
results or a descendant's resolved input array. Dynamic leaves skip
discovery. See [material publication](MaterialSystem.md#renderer-boundary).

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
  a scene proxy or a recorded component precache set. Structural edits use
  `GetPrimitivesUsingMaterials` with the already expanded family. Shader
  delivery uses `GetPrimitivesUsingShaderOwners` to match selected permutations.
  Both skip component discovery when automatic PSO precaching is disabled.
  Each matched component refreshes its requests once and keeps its proxy.
  Package reload separately finds direct users of replaced material addresses
  for component recreation. `GetUsedMaterials` reports game-thread bindings.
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
Collection can invalidate the results. Resolve retained keys again after a
safe point. Start a fresh context after reparenting or changing membership.

The structural edit owns its affected family. The compiler gathers changed
owners for the current quality and backend and refreshes automatic PSOs
after delivery. Compilation, resource installation and render commands carry
no query context or borrowed query results.

## Validation

Function edits find candidate graph owners through live
`DMaterialExpressionFunctionCall` objects. Check membership in the current
expression collection before changing bindings because history can retain
detached calls. Function and parameter collection dependency queries filter live
`DMaterialInterface` instances, including derived types, by the dependency
predicate.

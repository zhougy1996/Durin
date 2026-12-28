# Object Package Loading

Summary: Define object preload ownership and bindings, tag-based property resolution, override restoration ordering, and diagnostics.
Modules: Engine, CoreDObject

Last reviewed: 2026-12-28

## Binding ownership

Engine normalizes serialized names before construction. Admission and preload
share a package-local schema binding for each declaring owner, field name and
stored type. A binding selects a current, deprecated, removed or incompatible
route. Instance cursors own field consumption and container positions.

Name fixup binds canonical types on the owner. Worker serializers use the
package schema without consulting the global reflection registry.

At admission the load context binds the package tables, DAST and custom
versions, purpose, capabilities, editor filtering and target. Owner and worker
archives start from these same facts. Each export retains its own cursor.

The linker collects exact authored imports and deprecated routes in one
traversal. Removed nested fields contribute neither. A top-level v18 tag
without a reflected declaration can still be consumed by native Serialize.
Keep its possible imports without treating it as a live reflected property.
A reflected use of the same path takes precedence. Private preparation may
bind a candidate to a peer or resident package. Only established dependencies
can authorize a new scoped external load. Map keys and descendants of nested
deprecated fields can contribute dependencies without nested migration
evidence. Cooked packages retain all imports and declared hard packages.
Audit evidence describes the package,
including reused exports. PostLoad sees the deprecated fields actually consumed
by the object's archive.

The file worker holds a package lease while reading, hashing and decoding
detached tables. For loose bulk it validates segment and field hashes and
padding once. A successful validation produces a registration token with
a lease. The owner checks map class metadata and binds the validated resource
before constructing objects. Binding failure aborts before skeleton creation.
Later load failure retains ordinary resource-retirement ownership.

Check main and bulk sizes and modification times across preparation, before
construction and again after PostLoad. Cooperative writers respect the lease.
An external rewrite preserving both size and timestamp can evade these checks.
Refresh the catalog after replacing files externally.

## Package event graph

The request owns an iterative traversal. The shared in-flight package owns
the decoded linker, exact import paths and resolved package edges for one
catalog revision. Ordinary summary processing validates the schema before
creating any objects. Resolving redirects here makes the final package the
dependency. Cooked data also requires the declared hard package list.

The owner processes completed summaries in readiness order. Reverse edges
count unpublished dependencies. Leaves and newly unblocked parents enter
a ready queue. When a cycle is possible and no leaf can run, an iterative
low-link search finds strongly connected components whose outgoing edges
are all published. Undecoded dependencies block only their dependents.
Mark the whole component published before notifying its parents. Another
request can publish a shared dependency while traversal is suspended.
Recheck residency before construction and retain published exports across
yields.

Within a component, admit all package identities, create every skeleton and
initialize defaults, then bind imports to peers or completed dependencies.
An ordinary serializer looks up prebound objects without entering package
loading. Preload all exports before validation. Validate all members before
PostLoad and check the catalog revision again before publication. Successful
components transfer their pins to outstanding requests. On failure detach
linker annotations, retire new objects and release the pending identities.
Previously committed dependencies survive a failed importer.

An in-flight package owns its private application across host frames.
Fresh singletons retain their construction and preload cursors, bindings,
pins and batch claim while suspended. A second request for the same revision
can resume the same work. An active callback cannot reenter that application.
Cyclic components require synchronous peer preload and partial packages
retain existing live objects. Both finish on the owner in one event.
Private batch preparation admits its own sources and retains candidates
without publishing them or running PostLoad.

## Private construction and restore

CoreDObject owns [loading access and collection](../../ObjectSystem/GarbageCollection.md#loading-access-and-collection).
The shared loader claims the entire component before reserving root names.
New packages register privately. A partially resident package keeps its
identity and becomes private during restoration. Public lookup, enumeration
and ordinary name lookup omit both. Occupancy checks still protect the name.
An owner with a direct reference receives `InUse` on save during loading.
Only the package holding the registry entry owns retirement of its bulk
generation. On failure withdraw fresh roots and restore visibility of
existing packages after cleaning up new exports. Release claims and expose
every member before the first publication notification.

Native class flags opt in separately. `AsyncConstruct` allows only the
native constructor of a leaf with an explicit name, an already pinned
private Outer and no nested creation, registration or live services.
The worker owns unregistered storage until the owner accepts or discards
it. The owner checks occupancy again, registers the object, runs
PostInitProperties and hands off a strong reference. A leaf cannot own
untracked references to other objects across this boundary.

`AsyncRestore` allows the exact private export to consume an owner-prepared
archive with stable metadata, bound and pinned references and audited
serializer callbacks. A worker cannot traverse another export through this
authorization. The owner retains the graph and dependencies across the
event. Existing live exports, replacement graphs, implicit loads,
service registration and callbacks touching global mutable state remain
owner work. The owner resolves import paths and binds and pins their targets
before preload. Each linker lends at most one operation at a time. Independent
linkers can run concurrently. The owner completes registration, consumption
validation and override restoration before advancing the corresponding cursor.

Primary data assets, asset redirectors, asset import data and the four material
constant expression classes opt into construction and restore. Eligibility is
exact per class. Other classes and operations without an available loading
ticket or task scheduler execute on the owner.

## PostLoad and deferred work

After preload, validate the complete component before any PostLoad callback.
`AsyncValidate` permits read-only graph validation. `AsyncPostLoad` independently
permits private initialization. Both default to owner execution. The owner
checks the exact class, private batch membership, object and Outer readiness
and `IsReadyForAsyncPostLoad` before lending the object. A class must account
for the references its callback reads. A refused borrow leaves the work on
the owner. Failure of an executed operation rejects the component without
retrying the callback on another thread.

The linker installs disk membership and marks new exports pending. It visits
eligible exports in reverse order, retaining the cursor across worker events.
DeferredPostLoad finishes pending objects in reverse order on the owner before
publication. This final owner pass is synchronous because its callbacks can
publish side effects. `ConditionalPostLoad` consumes pending state before
entering the callback, then clears migration metadata. A material instance
can finish its parent before refreshing bindings even when the parent occurs
later in the same export traversal. Replacement and duplication mark their
graphs before notifications and use this same entry point on the owner.

During owner notifications a nested blocking load can finish independent
work. A public request that reaches a component on the notification stack,
directly or through an import, fails with `CircularDependency` before waiting.
This also applies when the nested request joins an already prepared job.
The outer component retains its application and publishes only after its
notifications finish. Internal `ConditionalPostLoad` ordering within a
component does not require a public load.

| Family | Execution boundary |
|---|---|
| Texture | Owner binds source metadata and admits platform-data caching. Detached build and decode work belongs to the texture compilation and cooked-load services. |
| StaticMesh | Validation can scan collision data and slot names on a worker when import data is absent or valid and owned by this mesh. Owner submits compilation. The existing builder prepares detached products. |
| BodySetup | Cache invalidation is local. An independent body can run on a worker. A body below an owner-only mesh defers with its Outer. |
| Material | Validation queries the global object index. The owner refreshes function bindings and parameter schema and submits compilation. |
| MaterialInstance | The owner completes the parent, refreshes overrides and dependency tracking, installs resources and notifies consumers. |
| World, actors and components | Owner callbacks retain registration and activation authority. |

## Loading failure ownership

Each `FPackageLinkerLoader` owns its package tables, export records, object table,
load bindings, schema bindings, compatibility evidence and one
`FPackageLoadContext`. The enclosing operation pins the managed objects. Linker validation,
export skeleton construction, preload field application and
authored-override restoration record the first owned failure in that context.
These internal phases return void. `SerializeExport` invokes `Serialize` or
`SerializeCooked` through `FPackageLoadArchive`; archive failures are captured
before the archive is destroyed. Restoration callbacks run only after successful
field consumption and report rejection through the same context. Failed contexts
skip subsequent export reads and callbacks. Separate or nested package operations
have separate contexts; no global last-error state is used.

Archive diagnostics retain the original failure identity, object path, field route
and archive code. Resolver failures retain their dependency context. Export
restoration failures also acquire the current object path.
Independent codec/schema operations and external dependency resolvers may retain
their value-returning result contracts; the consuming phase records their failure
once. Nested Preload failure only marks its calling archive as failed; the load
context retains the producer's owned diagnostic. Completion uses that same bound
context and skips error reconstruction or formatting when it already failed.
The archive's immediate error text for this case is only a status message; the
operation result carries the full producer diagnostic.
The ordinary linker boundary returns its existing detailed load result, and
private batch preparation returns its existing reason and owned cause.

Preload restores object values and authored intent; graph validation and PostLoad
remain separate. Phase boundaries stop on failure before graph validation,
notification or publication. Existing scoped rollback retires failed ordinary candidates and
private candidate ownership discards incomplete prepared graphs. Serializer
writes are not individually rolled back. The serializer/restoration callback
boundary catches exceptions once, retains the original message and object identity,
and returns through normal failure cleanup. An existing Archive failure takes
precedence over a later serializer exception. Once a first failure is retained,
the catch boundary returns without constructing a replacement exception error.
Field and container scope exits
compare the active exception depth with the archive's entry depth. During new
exception unwinding they only balance traversal scopes; they do not generate
unconsumed-value diagnostics that could replace the callback exception. Normal
scope exits retain strict consumption validation, including when loading was
entered from a caller that was already unwinding. If a serializer swallows an
exception after a stored value scope unwinds, completion rejects serializer
recovery and skips authored restoration. This conservative rule also applies
when that value or container was fully consumed before throwing; it records scope
unwinding rather than proving unread data. Partial values cannot be published.
Preload dispatch and export traversal
do not catch, rethrow or wrap that failure again. Constructor, validator and
PostLoad exceptions retain their enclosing operation boundaries.

## Object preload

`FPackageLinkerLoader::Preload(DObject*)` is the owner-thread, per-object loading
entry point. The loader owns the package application and its fixed field and
authored-override restoration behavior. It has no configurable preload/restore
callbacks or separately borrowed application object. Native class metadata is
already available; it requires no dynamic class-export preload. Skeletons,
template/default initialization, custom versions and schema bindings are ready
before the component binds imports and enters export traversal.

One temporary object annotation records the owning loader and export index. Both
ordinary component loading and private preparation use this same binding, without
routing scopes, admission-mode TLS or a second object index. The loading operation
still owns dependency admission, exact private reference resolution and candidate
visibility; a binding only answers which loader owns an already-held object.
`FArchive::Preload(DObject*)` reaches the owning loader through that annotation.
Native, transient, completed and detached objects without an active binding have
no preload work. Preload never discovers a package or starts an implicit public
load. Reading an object reference alone continues to bind a skeleton; it does not
automatically preload every referenced object.

Each export has only a `bNeedsLoad` flag, cleared before following its export Outer
or calling its serializer. Repeated and recursive requests therefore do not
serialize again, matching UE's NeedLoad cycle break. A recursive peer can still
be partly restored; the cleared flag does not promise complete values. Existing
objects excluded from restoration begin with no pending load work. Package
completion requires the preload cursor to finish and the owner to accept the
last pending result without a recorded failure. A worker cannot recursively
preload a peer. Serializers requiring that behavior stay on the owner.

Foreign-object preloads dispatch directly to the recorded loader/export and
preserve its first failure. The owning loader detaches its annotations before
component rollback or private candidate retirement, including
exception unwinding.
Private preparation attaches every prepared loader before any export is read;
its candidate graphs remain hidden from public asset lookup. Failed loaders do
no further work and newly created loaders on the same identities can retry.

After successful value restoration, the ordinary loader detaches its bindings
and keeps the export table and its strong references through component completion. Validation and disk membership use the full table. During partial
restoration only newly restored objects receive PostLoad.

The load service coordinates dependency-component validation, PostLoad and
publication after all member packages finish their export traversal. Private
preparation restores the complete batch before graph validation and never runs
candidate PostLoad. Neither a cleared NeedLoad flag nor a nested preload permits
publication of an incomplete component.

## Value and intent publication

Before applying tags, the loader initializes new authored exports marked
`bUseClassDefaults` from their paired templates. Existing objects and Complete
exports skip this copy. [Default initialization](../../ObjectSystem/Serialization.md#default-relative-tagged-properties)
remaps references within the exported graph and leaves override state untouched.
Import/reference bindings are selected for the package before value application.
Each export loads through `FPackageLoadArchive`, preserving per-instance field
consumption and container validation. Struct PostDeserialize finishes within
value traversal. During field consumption the archive stages Forced boundaries
for both reflected and custom serializers. After successful consumption it
records deprecated-field metadata and invokes the synchronous restore callback.
Unproven serializers require live path validation before publication. Filtered
contexts cannot publish observations. Both routes use only current reflected
bindings. A native-only field consumed by a serializer retains its value even
if an older package marked it Forced. Engine owns Forced-tag interpretation,
aliases, deprecated routing and version policy. CoreDObject owns pointer-free
state, eligibility proof and atomic publication. Neither ordinary Explicit tags
nor default differences create replacement intent. See
[authored property overrides](../../ObjectSystem/PropertyOverrides.md).

Recoverable gates precede graph validation and PostLoad notifications. Dependency
SCC validation, private graph preparation, cancellation and replacement rollback
retain their existing ownership. PostLoad migrations may explicitly change intent;
no cached restoration runs after them. Failed candidates release observations,
bindings and private graphs; previously published replacement graphs remain intact.

## Object-load timing and work

With `--startup-diagnostics`, owner-thread asynchronous object application buffers `AssetLoad` diagnostics and
emits them after an uninterrupted application slice taking at least 16 ms. `ObjectLoadTiming` names the root
request; `ObjectLoadPackage` reports each package's own time, serialized export
count and top-level property tags. Counts exclude package containers and do not
count all recursively nested values.

Collection is disabled by default. Disabled sessions do not read their clock,
copy the root identity, allocate package-statistic storage, enumerate exports for
diagnostic counts, or collect binding/strict-restoration work counters. Ordinary
load validation and publication are unchanged. The process flag and retained
Tracy zones are described in [CPU profiling](../../../Development/Build/Profiling.md#startup-and-load-diagnostics).

`ObjectLoadPhase` retains loading landmarks including `CreateExports`, `Preload`,
`SerializeExports`, `ResolveImports`, `ResolveReferences` and `PostLoad`, plus
schema, initialization and `ApplyOverrideLedger`. Migration evidence collection
is part of `ValidateSchema`. Candidate collection runs during serialization.
The synchronous restore callback is a child of serialization.

`inclusive_ms` includes children; `dependency_ms` includes nested other-package
work; `self_ms` excludes dependency work. `exclusive_ms` excludes same-package
children too and is the only additive measure. Per-phase `object_visits`/
`property_visits` count attributed work, not unique objects or fields. Deferred
graph validation and PostLoad retain their package identity. Use Tracy
`Asset.WorkerExport` for worker intervals and `Asset.DeferredPostLoadComponent`
for the owner pass. `Object.PostLoad` labels the exact class on either lane.
A nested parent interval is already included in its caller's elapsed time.

`ObjectLoadOverrideRestore`
reports fast/fallback objects and input path-token counts. Strict restoration
resolves reflected routes directly without replaying object serialization.
`ObjectLoadOverrideFallback` reports counts by `EOverrideRestoreFallbackReason`;
diagnostics are bounded per package/reason, without per-field logging or a second
object walk.

Timings are diagnostic unless collected in a comparable quiet qualification lane.
These diagnostics do not change scheduling, move work beyond Ready, or establish
a performance improvement from one sample.

# Object Package Loading

Summary: Define object preload ownership and bindings, tag-based property resolution, override restoration ordering, and diagnostics.
Modules: Engine, CoreDObject

Last reviewed: 2026-12-30

## Binding ownership

Engine resolves each admitted field by normalized owner, name and stored
type. Dependency selection, preload and override restoration must agree on
the current, deprecated, removed or incompatible route. Field consumption
and container positions are local to the instance.

The owner binds canonical types and any reflection data needed by worker
serializers. Workers cannot query the global reflection registry. Owner and
worker archives use the same package identity, versions, purpose,
capabilities, editor filtering and target.

A package shares resolved field identities across exports. The lookup
distinguishes stored owner, name, full type, native ownership and the target
class for root fields. Each occurrence keeps its own payload offset and
provenance. The owner checks sibling collisions after redirects and applies
removal and deprecation policy at each use. Native serializers still supply
their own descriptors when reading named fields.

The reader verifies dependency entries against the encoded references before
handoff. For authored packages the owner checks the reflected fields on each
import route, stopping at a removed ancestor. Cooked entries identify targets
directly. A yield or recursive preload must preserve the input, binding
decisions and consumption state without repeating callbacks.

Only stored identities contribute compatibility evidence. An audit can
summarize repeated uses of the same identity change. Container positions,
traversal order and the number of matching elements are incidental.
After identifying a removed authored field, the linker skips its
value subtree. Descendant aliases produce no load evidence and cannot cause
identity collisions. The discarded field still recommends a canonical resave.
This does not relax wire validation or collisions within a visited sequence.
Map keys and descendants of deprecated fields retain active imports without
adding deprecated route evidence. Field ownership comes from the stream or
nested tag.
An authored field removed from reflection contributes no dependency, even
inside a container. A native field contributes its own references regardless
of reflected names. A shared target remains live if any admitted use survives.
Private preparation and ordinary loading use the same admitted paths.
Cooked loading rejects removed fields and requires the cooked projection.
Load audits include compatibility changes on reused exports.
PostLoad sees the deprecated fields actually consumed
by the object's archive.

The file worker holds a package lease while reading and verifying the
main image. For loose bulk it checks companion extent and descriptor
metadata, retaining the same lease in the binding. The owner checks map
class metadata and registers the resource before constructing objects.
Serializers or PostLoad may demand verified fields. Otherwise loading and
partial restoration leave external bytes unread. Same-size corruption can
surface on first access without blocking unrelated fields. Binding failure aborts before skeleton creation.
Later load failure retains ordinary resource-retirement ownership.

## Package event graph

Requests subscribe to roots in one CoreDObject graph. Each package owns
the load data, exact import paths and resolved package edges for its
execution. The graph indexes the resolved logical name by `FPackageId` and
checks path equality before joining. An ID collision fails the conflicting
request or importer and leaves the original execution intact. Predictions
are optional and cannot force a join. Authored summaries resolve redirects
and filter inactive uses before adding required dependencies. Cooked
packages link required edges from the registry at read admission. The owner can
start child reads while the parent is decoding. A reading package remains
outside the setup barrier and cycle search until its summary completes.
Unknown or newer unsupported custom versions fail before construction.
Field identity collisions, incompatible admitted types and malformed
values must prevent graph validation, PostLoad and publication of the
affected package. A private constructor or serializer may already have run.
Construct-free inspection remains a separate operation.
Cooked summary processing still verifies the main image against the manifest
and rejects disagreement between resolved import packages and scheduled
edges before construction. Exact object paths remain necessary for binding.

A package can start creating exports once its required closure has completed
setup. Binding needs the target skeletons. An import can resolve an exact
private object through its dependency edge while ordinary lookup remains
empty. Serializers start when the required bindings are in place. The linker
keeps the necessary export data and object pins alive across yields.
A pointer needs only identity. Use [Preload](#object-preload) for a
specific value read.

Validation waits for dependency serialization. PostLoad waits for validation,
and the deferred owner pass waits for eligible worker callbacks. Only final
publication requires committed outgoing dependencies. A failure propagates
to unpublished importers. Committed dependencies remain subject to normal
residency and GC. Loading does not undo earlier PostLoad side effects.

The owner wakes importers when a prerequisite changes. An iterative low-link
search identifies cycles during setup. Cycle peers create all skeletons
before binding and never wait for a peer to publish. They coordinate phase
readiness and check all input generations before exposing references.
The file worker captures main and companion sizes and modification times
under the package read lease. The owner checks those stamps before construction
and again before publication. A mismatch fails with `StaleData`. These probes
cannot detect external edits that preserve both attributes. The lease excludes
cooperating writers through publication. Release it before notifying observers
so immediate resaves can acquire write access. Field reads verify external
payloads separately.
Refresh the catalog after replacing files externally.
The owner also checks each admitted physical locator against the catalog before
construction. At publication it checks all locators under one shared registry
lock through the visibility change. File IO, cleanup, failure propagation
and change notifications run outside that lock. Resident reuse needs no
source lookup. Catalog revisions still protect registry mutations.

Each package owns its name, existing objects and completion. Each linker
retains its own export cursors.
Cycles and partial restores stay on the owner and can yield within a pass.
A targeted flush resumes the same work without the interactive deadline.
Private batch preparation admits its own sources and retains candidates
without publishing them or running PostLoad.

## Private construction and restore

CoreDObject owns [loading access and collection](../../ObjectSystem/GarbageCollection.md#loading-access-and-collection).
The owner reserves each package name when starting its exports.
New packages register privately. A partially resident package keeps its
identity and becomes private during restoration. Public lookup, enumeration
and ordinary name lookup omit both. Occupancy checks still protect the name.
An owner with a direct reference receives `InUse` on save during loading.
Only the package holding the registry entry owns retirement of its bulk
generation. Failed loads release their own claims and discard newly created
objects. Restoring a partial package preserves its existing objects and
makes them visible again. Package change notifications identify individual
packages and carry no ordering guarantee across a cycle.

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
before preload. The owner completes registration, consumption
validation and override restoration before advancing the corresponding cursor.

Primary data assets, asset redirectors, asset import data and the four material
constant expression classes opt into construction and restore. Eligibility is
exact per class. Other classes and operations without an available loading
ticket or task scheduler execute on the owner.

## PostLoad and deferred work

After preload, validate the complete component before any PostLoad callback.
`AsyncValidate` permits read-only graph validation. `AsyncPostLoad` independently
permits private initialization. Both default to owner execution. The owner
checks the exact class, owning package, object and Outer readiness
and `IsReadyForAsyncPostLoad` before lending the object. A class must account
for the references its callback reads. A refused borrow leaves the work on
the owner. Failure of an executed operation rejects the component without
retrying the callback on another thread.

When binding ordinary exports for preload, the linker marks new objects
pending PostLoad. Existing objects retain their state. The export's
`bNeedsLoad` breaks recursive serialization and the object's pending bit
prevents repeated PostLoad. Eligible private callbacks may run on workers.
The owner finishes pending PostLoad work before publication and can yield
between callbacks while the component remains private. Each callback
runs to completion. `ConditionalPostLoad` consumes pending state before
entering the callback, then clears migration metadata. A material instance
can finish its parent before refreshing bindings even when the parent occurs
later in the same export traversal. Replacement and duplication mark their
graphs before notifications and use this same entry point on the owner.

During owner notifications a nested blocking load can finish independent
work. A public request that reaches a component on the notification stack,
directly or through an import, fails with `CircularDependency` before waiting.
This also applies when the nested request joins a prepared execution.
Internal `ConditionalPostLoad` calls can finish a peer without a public load.

Each package records disk membership and its resave hint at completion.
The owner releases the package's name claim and private state before
notifying observers. `IsFullyLoaded()` also accounts for subsequent loss
of exports to GC. It does not determine whether an individual export
needs PostLoad.

| Family | Execution boundary |
|---|---|
| Texture | Owner binds source metadata and admits platform-data caching. Detached build and decode work belongs to the texture compilation and cooked-load services. |
| StaticMesh | Validation can scan collision data and slot names on a worker when import data is absent or valid and owned by this mesh. Owner submits compilation. The existing builder prepares detached products. |
| BodySetup | Cache invalidation is local. An independent body can run on a worker. A body below an owner-only mesh defers with its Outer. |
| Material | Validation queries the global object index. The owner refreshes function bindings and parameter schema and submits compilation. |
| MaterialInstance | The owner completes the parent, refreshes overrides and dependency tracking, installs resources and notifies consumers. |
| World, actors and components | Owner callbacks retain registration and activation authority. |

## Loading failure ownership

Each package operation owns its input, bindings and first failure. The
enclosing operation pins the managed objects. Preserve Archive diagnostics
past the lifetime of the Archive. Restore authored intent only after successful
field consumption. Once a failure is recorded, stop subsequent export reads
and callbacks in that context. Independent operations keep independent errors.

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
notification or publication. The loader retires failed ordinary candidates and
private candidate ownership discards incomplete prepared graphs. When completing a partially loaded package,
the load scope pins the pre-existing objects. The linker checks their stored
fields without reapplying defaults or serialized values. Failure retires only
new objects in that package. Serializer writes to new objects may be partial.
Array and Map replacement can populate cleared storage directly. Parent Struct
patches use the existing baseline. Complete Struct reads still need constructor
defaults for members absent from older assets. The serializer/restoration callback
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
template/default initialization and required version checks precede value
restoration. Bind imports before serializers can use them.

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
preserve its first failure. If the owner explicitly requests a value while
the target linker has a worker restore in flight, it joins and consumes that
restore before accessing the linker. The owning loader detaches its annotations before
retiring ordinary or private candidates, including
exception unwinding.
Private preparation attaches every prepared loader before any export is read;
its candidate graphs remain hidden from public asset lookup. Failed loaders do
no further work and newly created loaders on the same identities can retry.

After successful value restoration, the ordinary loader detaches its bindings
and keeps the export table and its strong references through package
completion. Validation and disk membership use the full table. During partial
restoration only newly restored objects receive PostLoad.

The load service coordinates validation and PostLoad across cycles. Private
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

With `--startup-diagnostics`, a blocking flush taking at least 16 ms reports
`ObjectLoadTiming` for the requested root and `ObjectLoadPackage` for the
work observed during that flush. A flush can join a partially complete load.
Use the [async event trace](AssetStreaming.md) to examine queue delays, reads
and work outside that interval. Export counts exclude package containers
and property counts cover top-level tags. Diagnostics are off by default. The process flag and retained
Tracy zones are described in [CPU profiling](../../../Development/Build/Profiling.md#startup-and-load-diagnostics).

`ObjectLoadPhase` retains loading landmarks including `CreateExports`, `Preload`,
`SerializeExports`, `ResolveImports`, `ResolveReferences` and `PostLoad`, plus
schema, initialization and `ApplyOverrideLedger`. `ValidateSchema` covers export
and dependency admission. Field migration evidence is collected when preparing
the fields for preload. Candidate collection runs during serialization.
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

# Asset Packages

Summary: Define asset identity, canonical DAST packages, runtime residency, loading, and inspection.

Modules: Core, AssetRegistry, Engine, CoreDObject, AssetMaintenance, AssetTools

Last reviewed: 2026-12-08

Durin object assets are stored as versioned `.dasset` packages. A package is a
residency and persistence container with zero or more independently addressable
top-level assets. Every direct persistent export is a top-level asset; its
descendants use the ordinary Outer hierarchy. Outer defines structural
containment and object paths, but is not by itself a GC strong reference.

## Runtime Bootstrap

The host calls `InitializeAssetRuntime` with the final Authored or Cooked
configuration before `DObjectInit` registers reflected types and constructs CDOs.
The singleton starts with requests closed; its construction does not initialize
the runtime. First initialization installs configuration without accessing
reflected classes or loading default assets. In the Cooked domain it first
publishes the catalog and references from the registry index bound by the v2
Cook manifest. Startup checks the index before publishing. A missing or modified
package is reported on disk load, and a resident lookup reuses the loaded object.
Legacy v1 manifests discover the same catalog from their listed DAST headers.
Default material and game preload services remain later Engine responsibilities.

Startup CDOs may synchronously load static assets in the selected domain.
Asset lookup requires a published catalog. Authored catalog discovery remains
in project initialization; cooked manifest admission happens during bootstrap
so early CDO loads have the final cooked identities. Loose cooked fixtures with
no manifest retain their explicit catalog setup. Default-asset preload remains
later Engine work.
Canonical intrinsic and generated type identities are published before default
construction. Constructors must not depend on a World, initialized rendering,
or deferred callbacks to
establish their defaults. Package graph construction and restoration retain the
guarded-load restrictions below; startup admission does not permit implicit
loads from those protected callbacks.

Running initialization is idempotent for identical configuration and rejects
replacement. Closing request admission enters shutdown, not an uninitialized
state: initialization stays rejected until shutdown has drained and retired the
previous lifetime. Shutdown before initialization or after completed shutdown is
safe. Configuration queries require successful initialization and retain the
last configuration after shutdown. Standalone asset tools and Engine-backed test
hosts initialize explicitly; CoreDObject-only hosts remain Engine-independent.

Package and asset path identity compares case-insensitively through FName;
GetView, GetAssetName and string output preserve display spelling. Case-only
editor rename updates that spelling while retaining identity equality.

## Public Capability Boundary

Persistent metadata consumers include `AssetRegistry/Catalog.h`,
`AssetRegistry/References.h`, and `AssetRegistry/Scan.h`. Engine exposes narrow
capabilities: `Asset.h` for resolution, residency, loading, and cooked payload
reads; `Asset/Mutation.h` for exact mutation; and
`Asset/PackageSerialization.h` or `Asset/PackageInspection.h` for package
serialization, saving, and construct-free inspection. Asset creation,
duplication and import operations belong to `IAssetTools`; `ObjectTools` owns
delete entrypoints and the asset delete model. Editor
save/reload policy belongs to FileHelpers and PackageTools, as defined by
[Editor Asset Tools](../../../Editor/Architecture/Assets/AssetTools.md).
Engine exposes no generic asset-construction operation. `AssetCook.h` owns Cook
reachability and publication. Developer `AssetMaintenance` owns project-wide
compatibility and canonical-resave batches.
`Asset/PackageRemoval.h` exposes batch residency release and checked catalog
removal; selection and confirmation belong to `ObjectTools.h` and
`AssetDeleteModel.h`, with companion ownership queries in
`AssetTools/AssetCompanionOwnership.h`, as defined by
[Asset Catalog And Mutation](AssetCatalogAndMutation.md#deletion-and-fix-up).

Ownership is deliberately one-way:

- `CoreDObject` owns format-neutral linker tables, canonical tagged values,
  production DAST v12 reads and writes, generic live graph capture, package persistence,
  and bounded validation. See [Package Persistence](../../ObjectSystem/PackagePersistence.md).
- `AssetRegistry` owns canonical mounted-file discovery, bounded front-matter
  reads, and immutable package metadata/dependency snapshots.
- `Engine` prepares asset-specific capture inputs, applies validated linker
  tables to unpublished object graphs, owns residency, and provides transient
  exact inspection and mutation tools. Engine contains no package-table or
  tagged-value wire parser.
- `AssetMaintenance` owns deterministic compatibility/resave plans,
  fingerprints, stale checks, reporting, and publication rollback. It is not
  linked into the game Runtime.
- Asset-family Runtime/Editor modules own canonical imported data, domain
  payload codecs, build/DDC recipes, save readiness, and Cook contributions.

## Paths And Mounts

Package identities are extensionless `FPackagePath` values such as
`/Engine/Materials/Default` or `/Game/Levels/TestLevel`. A top-level object adds
an explicit asset name, for example
`FTopLevelAssetPath("/Game/Levels/TestLevel.TestLevel")`; a complete object path
may append a relative Outer chain such as
`FSoftObjectPath("/Game/Levels/TestLevel.TestLevel:Root.Component")`.
`FSoftObjectPath` also represents the package itself when the asset name and
subobject path are absent. `IsPackage()` identifies that form. The first
package-path segment must match a registered mount and resolves relative to
that mount's single content directory. Optional importer source hints use a
separate explicitly based physical-path contract and never resolve through
package mounts.

Ordinary `FPackagePath::TryCreate` remains mount-bound. Cook staging may use the
explicit `TryCreateProjectContent` factory for a canonical `/Game/...` target
before the fixed output mount exists; that exception admits no other namespace.

Path factories `TryCreate` and `TryCreateProjectContent` return `bool`.
Use `TryCreateWithDiagnostic` at input boundaries that need to report failure
details. Deferred project-content and subobject-composition factories expose only
success; they have no diagnostic consumer. `FPackagePath::IsValid(text)` is a
boolean predicate. Both factory forms share validation and preserve
the output on failure. Diagnostic factories return
`std::expected<void, FObjectPathError>`; soft-reference assignment returns
`std::expected<void, FSoftObjectError>`. Path errors own the subject, component
index, byte limits and mount classification. Soft-object errors own the expected
and actual identities and retain a path cause only when object-path construction
fails. Failed factories do not publish output paths; failed soft-reference
assignment leaves authored identity and loaded-cache state intact.
`TrySetObject(nullptr)` is a successful reset. The weak cache is populated by
lookup or loading, not by a separate loaded-object setter.
`ToString` overloads in `AssetPath.cpp` and `SoftObjectPtr.cpp`
generate prose at UI, logging, command, and legacy string adapters. Semantic tests
assert codes and context.

Package, asset, and subobject identities compare case-sensitively by canonical
UTF-8 spelling. Factories reject invalid separators, empty components, and
inputs beyond the frozen component or complete-path bounds.
The complete path stores only those two interned names and one optional dotted
subobject string, and subobject traversal uses non-owning component views.
Discovery rejects case-only duplicate logical package identities.

The immutable Core mount registry publishes `/Engine/` and `/Game/` plus
validated project-declared extension/external-source mounts and the admitted
plugins' read-only `/Plugins/<Id>/` content roots. The
[plugin resource contract](../../../Workspace/Plugins.md#plugin-content-shaders-and-configuration)
owns selection and dependency policy. Typed
resolution distinguishes invalid paths, unknown mounts, unavailable content
directories, escapes, missing files, forbidden dependencies, and read-only
write policy. Existing paths and not-yet-created destinations are checked
against canonical content directories, including symbolic-link targets.

`FMountPaths::OnMountPointsChanged` broadcasts on the owner thread after a committed
publication or test-registry replacement/restoration. Failed publication emits
nothing; callbacks read the committed table. Derived caches invalidate explicitly,
and native browser providers invalidate discovery/filter caches. There is no
mount-registry revision API; tests observe committed events and table contents.

The physical package filename is the resolved virtual package path plus
`.dasset`. A nonempty external BulkData closure uses the stable sibling
`.dbulk`. The file does not select an asset: top-level names are serialized
explicitly, and inner objects append a colon plus their relative Outer chain,
for example `/Game/Objects/Test.Mesh:Root.Component`.

The mounted `FPackagePath` is part of package validation. DAST includes that
identity in its canonical name table, and every header, complete-read,
inspection, mutation, relocation, Cook, and admission call supplies the exact
identity expected for the physical file. Moving a package therefore requires a
canonical rewrite preserving the source version; a caller cannot validate the same bytes under an
arbitrary path.

## Runtime Lifetime

`DPackage` is an Outer-less object-graph root. CoreDObject's global object and
package registry resolve the same published package by its full logical name.
For example, the package of `/Game/A/Water.Water` has the object name
`/Game/A/Water` and its export has the name `Water`. `CreatePackage` returns
the existing live asset package for that path or creates one without rooting it.
Package relocation updates the object name and registry key together. Compiled-in
packages use `/Cpp/<Module>`; module lookup uses the module name. PIE sessions
receive distinct transient package names. NewlyCreated and Dirty record editing state.
Each reachable export keeps its package alive through Outer. Siblings have independent lifetimes.

[Asset Residency](AssetResidency.md) defines runtime owners, editor Standalone
flags, partial loading, failure handling and checked unloading.
Launch chooses the host retention policy before CDO construction, independently
of the Authored/Cooked payload domain. Private preparation and preview graphs
retain their actual operation/session owners.

`LoadPackage(FPackagePath)` owns closure admission and residency.
`LoadObject(FSoftObjectPath)` resolves an exact top-level asset or descendant,
follows asset-level redirects, loads the owning package, and selects the exact
object. No load API derives an asset name from a package leaf, and a catalog
miss never guesses a filename.

Synchronous `LoadPackage` and `LoadObject<T>` return nullable pointers. The ordinary
`LoadObject<T>(Path, Flags)` overload warns once on failure unless `NoWarn` or
`Quiet` is set. The object diagnostic overload and `LoadPackage` leave presentation
to the caller. An optional caller-owned `FAssetLoadReport` carries identity and
work counters. A final optional
`std::optional<UnifiedError::FError>* OutError` receives an owning cause on failure
and is reset on success, including resident loads. Dependency failures retain
their original error ID and carry the dependency path in the error context.
Returned pointers observe existing
package residency; they add no GC owner or rollback guarantee.
Use `NoWarn` when an ordinary object load expects failure as part of fallback or
probing. Request the optional error when the caller displays,
collects or classifies the actual cause. Editor asset opening and property loading retain actionable
diagnostics. Cancellation, busy admission and pending projections are checked by
the request, package and registry owners. Compatibility inspection obtains format
support and failed-read evidence from its reader. Status-only operations that propagate diagnostics return
`std::expected<void, UnifiedError::FError>` directly. The
[unified error contract](../../Core/UnifiedError.md) separates error identity from
wording; domain states remain authoritative for operation decisions.
For bounded ownership, use `FStreamableManager::RequestSyncLoad` or `RequestAsyncLoad` from
`Engine/StreamableManager.h`. Both return the same `FStreamableHandle`. Active
successful handles strongly retain the selected package/object. Loading adds no
implicit runtime cache pin. Editor Standalone retention is visible on each asset object.
[`ReleaseHandle()`](AssetStreaming.md#observation-and-retention) and handle
destruction drop that handle's strong references. Other handles,
Worlds, reflected references and native strong owners continue to retain shared
graphs. Package resources retire only when the actual graph retires.

Editor code uses `DPackageTools::UnloadPackages` from
`PackageTools.h` for synchronous checked unloading.
The batch reports whether candidate packages actually left the resident set and supplies
diagnostics for unsaved or referenced packages.

The optional caller-owned `FAssetLoadReport*` is a request summary: paths,
catalog revision, file reads, mutation counts and compatibility counts. Public
load calls reset it for each request, including resident hits and early rejection.
The load result carries the terminal error. Streamable handles expose an optional
error along with their load progress and counts.

Detailed mutation records, identity normalization and deprecated-field routes live
in `Asset/LoadAudit.h`. Tools opt in with `FScopedAssetLoadAudit`, which resets a
caller-owned `FAssetLoadAudit`, collects synchronous loads and their dependencies
executed in that scope, and restores the previous collector on exit. Nested scopes
are independent, including exception unwinding. Async submission does not retain
or inherit a collector. The scope owns
no asset references and is not a completion or residency mechanism.

Compatibility processing and canonical-resave recommendations always run.
Without an audit collector, the linker counts changes without constructing detailed
evidence records or their logical paths. Successful per-package application emits
its optional evidence; mutation callbacks observed before a later root failure
remain in the audit. Construct-free maintenance inspection retains its own explicit
audit output and does not require live loading. CanonicalResave checks its scoped
audit for non-upgrade mutations before saving.

Read errors retain their category and diagnostic text. Resource registration and
storage failures are translated at the asset boundary; their backend error types
are not exposed by completed-load errors. Inspect `error()` only after testing failure.
Codec status and pending-component dependency bindings remain separate from these
completed-load values because bindings may expose incomplete package skeletons.

Streamable request ownership and batching are defined by [Asset Streaming](AssetStreaming.md).
Use `FStreamableManager` from `Engine/StreamableManager.h`; all managers reuse this
package loader. `IsPackageLoading` continues to describe incomplete live object
construction; handle completion also covers queued/reading requests.

The internal DAST codec accepts dependency bindings for package and exact-object
resolution. Ordinary loading supplies loader-only bindings and transfers
completion to a scoped owner of incomplete packages. Explicit private policies
retain their own cleanup callback and operation guarantees; the codec requires
that callback when completion is not owned by the ordinary loader. Both bindings
use the supplied source exclusively. Direct ordinary linker application discards
its candidate on failure but retains independently completed dependencies.

A policy can enable `bRejectImplicitLiveLoads`. During synchronous graph
application on the calling thread, live package/object loads and non-null soft
resolution/loading then fail with `InUse` before resident lookup or file access.
This includes calls made by constructors, `PostLoad`, and policy callbacks.
The rejection remains recorded in enclosing guarded loads, so ignoring its
return value cannot publish a successful graph. Graph application checks the
record after construction and before returning success and uses policy rollback
on failure. Scope exit restores normal loading. This guard does not intercept
raw object lookup, direct file I/O, or work dispatched to another thread; it does
not pin provider code or establish a complete Cook input session.

Editor tools can unload a batch of packages, explicitly discarding unsaved edits
when requested. GC restores editing flags on surviving objects. The batch result,
partial-package behavior and Cook rollback rules are defined in
[Asset Residency](AssetResidency.md).

## Reference Model

Choose a reference by ownership and loading behavior:

| Type | Persistent meaning |
| --- | --- |
| Reflected `TObjectPtr<T>` | Hard package dependency. It loads and retains the target, participates in GC, blocks unload, and blocks deletion outside the deletion set. |
| Reflected `TWeakObjectPtr<T>` | Transient, non-owning handle to an already loaded object. It is omitted from authored and cooked packages. |
| Reflected `TSoftObjectPtr<T>` | Typed exact-object identity without eager loading or retention. It persists an authored `FSoftObjectPath` and keeps only an invalidatable weak runtime cache. |
| `FPackagePath` or path string | Service-defined package identity whose owner specifies persistence, move, and load behavior explicitly. |

An invalid default `FSoftObjectPath` is the null soft-reference value. A typed
soft reference resolves only exact object paths, so a package-only path yields
no object through `Get()` or `LoadSynchronous()`.
`Get()` looks up an already loaded object without file I/O, follows catalog
redirects, and refreshes its weak cache automatically. An independently loaded
object is visible to every matching soft reference; cache invalidation does not
require callers to resolve or repopulate references. `LoadSynchronous()` is the
explicit loading member and returns a typed pointer or null. Null references
return null from both members. `IsNull()` tests authored identity, `IsValid()`
tests loaded-object availability, and `IsPending()` means a non-null identity
without a matching live object; it does not mean an async request is active.
`ResetWeakPtr()` drops only the cache, while `Reset()` also clears identity.
`ToSoftObjectPath()` exposes the authored `FSoftObjectPath`; assigning a new path
resets the cache. These members preserve authored identity through redirects,
GC, and reload, including equality, hashing, ordering, and serialization.
Lookup, validity checks, and loading run on the owner thread; copying path/weak
values performs no lookup. Engine supplies routing/loading through internal
CoreDObject operations and enforces guarded-load access even for cache hits.
Standalone CoreDObject can find live package objects without Engine.
Tools needing missing/type/redirect diagnostics use
`ResolveAssetObjectPathForOperation` or the optional error output of `LoadObject` explicitly; diagnostic
results and null policies are not part of the pointer's ordinary API.

Hard imports identify an exact top-level asset in another package. Soft
references serialize complete canonical object paths. AssetRegistry persists
package-level hard, soft, redirect, and searchable-name facts; exact
object/property/container occurrences are computed transiently by Engine only
for tools that need a concrete edit. See
[Asset Catalog And Mutation](AssetCatalogAndMutation.md).

## Canonical DAST Format

DAST has permanent format identity
`3c59d1a9-6ceb-4e4c-b059-452db0a5af56`, diagnostic name
`Durin.BinaryFormat.DAST`. The current wire version, supported readers, and
corpus-transition policy are defined by
[Versioning](../../ObjectSystem/Versioning.md#authored-package-policy).

`CoreDObject`'s `DObject/PackageFormat.h` is the sole code authority for the
DAST magic, identity, format and object-stream versions, supported-reader set,
and persisted-projection reader-policy fingerprint. AssetRegistry and Engine
consume those constants directly and publish no independent package-format
copy.

### Envelope And Sections

DAST v12 main images contain the 64-byte DURF v1 preamble, a 32-byte DAST format
header, and a directory of 48-byte entries. The required contiguous
sections, in order, are:

1. Registry
2. Names
3. Imports
4. Exports
5. Types
6. Schemas
7. Values
8. Bulk Directory
9. Inline Bulk

Each directory entry declares one section kind, version, absolute offset,
extent, and XXH3-128 digest. Sections are contiguous, nonoverlapping, and
completely consume the declared file. Duplicate, missing, reordered, gapped,
overlapping, overflowing, trailing, or hash-mismatched sections are invalid.
With the base nine entries the first section begins at byte 528. Packages
containing editor thumbnails set required feature bit 8 and append the Thumbnail
Directory and Thumbnail Images entries. Their first section begins at byte 624.
The thumbnail directory stores the count and sorted package-relative export
paths, image dimensions, relative byte offsets, lengths and XXH3-128 digests.
An empty image has zero dimensions and length. Image ranges cover the payload
contiguously. An editor can read the front matter, directory and selected image
ranges through `ObjectPackage::LoadThumbnailsFromPackage` without loading a
package object. Missing names are omitted from a successful result. Capture omits discarded exports and
omits both sections when cooking with editor-only data filtered. Packages
without thumbnails retain the original nine-entry encoding.

In export table version 2, each record ends
with a little-endian 32-bit object flag mask after its Outer index.
[Asset Residency](AssetResidency.md) defines the loadable flags.

The declared discovery header ends after Imports. Registry, Names, and Imports
are therefore wholly front-matter resident; ordinary discovery never reads
Exports, Types, Schemas, Values, or payload bytes. Default bounds are 16 MiB
for front matter, 1 GiB each for the main and external bulk images, 1,048,575
table entries or container elements, 1 MiB strings, and value depth 64.

Registry records the package identity and a canonical list of top-level asset
records. Each record binds an export id to `FTopLevelAssetPath`, class, and an
optional exact `FSoftObjectPath` redirect destination. Shared sorted
hard/soft/searchable package facts, export count, and exact external-bulk extent
and digest remain package-level. Registry section version 4 includes a separate sorted
build-package dependency list from authored save events; it creates no runtime
imports, plus versioned optional primary ID and bundle data in each top-level
record. DAST v12 uses registry-v4. The rebuildable
AssetRegistry cache schema is 7. See [Primary Asset Management](PrimaryAssetManagement.md). No package class, redirect, or
main-export id exists at package level.

### Defaults And Version Policy

Ordinary `SavePackage(Package)` writes v12 deltas against paired class/default
subobject values. `SavePackage(Package, {.Mode = EAssetPackageSaveMode::Complete})` and
`FAssetPackageSerializationOptions::Mode` explicitly select complete snapshots.
Bundle saving propagates the same selection; cooked saves always emit complete
values. A failed delta plan reports its reason without silently changing modes.

Baseline tags, inherited Struct defaults, whole-container replacement, Forced
intent, and explicit hard references follow
[Default-relative logical planning](../../ObjectSystem/Serialization.md#default-relative-logical-planning).
The loader initializes unpublished delta objects from reflected defaults and
remaps template references; explicit complete exports skip that initialization.
Missing or incompatible constructor-created default children reject delta saves,
and `NoClassDefaultObject` classes require complete snapshots. Reference binding,
validation, and PostLoad still precede publication.

Native fields remain complete without a reflected copy contract. The intrinsic
DObject identity node has no authored values; material compatibility uses package
custom versions. Ordinary loading allocates no authored-override ledger; only
Forced boundaries restore replacement intent. Detached relocation and reference
rewrites use the same validated current-format closure.

### Linker Tables And Canonical Values

`DObject/PackageLinker.h` is the format-neutral contract. `FLinkerTables` owns
the package summary, canonical names, recursive serialized types, schemas,
custom versions, imports, exports, property tags, provenance, values, and BulkData
placement facts. `FPackageIndex` represents null/import/export identity without
exposing wire arithmetic.

`FLinkerTables::TryResolvePath` returns `std::expected<void, FLinkerError>` with a typed cause,
requested/failed package indices, and the relevant table size. Detached
`ObjectPackage::BuildCanonicalMapKeyToken` returns `std::expected<void, FCanonicalMapKeyError>`
with the failing kind, type parameter, value/count context, and an owned
outer-to-inner field/array route. Both publish output only on success. Their
`ToString` overloads are implemented in `PackageLinker.cpp` and
`CanonicalMapKey.cpp` and generate text at presentation or legacy adapters;
neither migrated API accepts an error output parameter.

The closed value domain covers scalar integers and floats, Bool, String, Name,
Guid, Enum, intrinsic math values, Struct, fixed and dynamic arrays, Map, hard
and soft references, bytes, and BulkData. Every property tag carries declaring
type, field name, recursive structural type, implicit/explicit/forced
provenance, and a detached value. Map entries are ordered by CoreDObject's
canonical logical key token; insertion order and hash-table history cannot
change package bytes. Floating NaNs use canonical bit patterns while signed
zero and infinities retain their exact bits.

The writer freezes all names, types, schemas, versions, package indices, Outer
topology, field identities, reference closure, and bulk placements before
emission, assigning stable one-based ids. Late discovery, duplicate identity, invalid topology, unsupported
value kinds, malformed UTF-8, noncanonical order, arithmetic overflow, or a
limit failure aborts without replacing either output. Identical logical input
and identity produce byte-identical main/bulk output.

`ReadPackageRegistry(...)` validates only the declared front matter and
physical main/bulk extents before publishing package-level metadata.
`ReadPackage(...)` validates the complete main image and exact external
segment into a detached linker model. It checks tables, indices, topology,
types, values, section and payload digests, range placement, complete
consumption, canonical table/field/key order, numeric ranges and NaN representations,
Struct baseline context and reference closure before replacing its output. These
constraints are checked directly while decoding; reading never invokes the writer.
`ReadPackageMetadata(...)` uses the same main-image checks without reading external
payload bytes, retaining the supplied external extent and digest binding instead.
Encoding validates its detached input and publishes the writer result directly;
it does not parse the freshly generated bytes again. Canonical round-trip
comparisons belong to contract tests, including resigned malformed-input sweeps.
Registry reads additionally validate the caller's mounted package identity. Both
readers publish owned results without retaining input spans. Neither constructs a
`DObject`, resolves dependencies, invokes callbacks, or writes files.

All six public freeze/write/read entry points return `FPackageWriterResult` or
`FPackageReaderResult`, with success derived from the typed failure category.
Each failure retains a specific reason and an owned logical path or subject. Nested envelope, Linker, canonical Map-key and
writer failures are formatted where they are produced, preserving their details
without retaining another operation result. A recorded inner value failure survives the outer
property decoder. `FormatPackageError` owns codec prose; Engine and Registry
adapters format explicitly while their outer result contracts remain separate.

### BulkData Closure

Bulk Directory binds each `BulkData` value to an Inline Bulk or external raw
`.dbulk` range; Registry binds the complete external segment. Placement,
alignment, padding, and digest rules are defined by
[Package Bulk Data](../../ObjectSystem/BulkData.md#dast-v12-authored-placement).
Payload bytes remain opaque to the package format; asset families own their
schemas, interpretation, and [data lifecycle](AssetDataLifecycle.md).

## Production Save And Load

Engine's save boundary walks each live object's ordinary
`DObject::Serialize(...)` Archive to discover and then capture the complete
effective graph. It resolves defaults and authored provenance, freezes object
and field manifests, converts every value into detached CoreDObject linker
tables, and calls `WritePackage`. Encoding never dereferences the live graph.
A graph, field, reference, version, or value first seen after discovery is a
save failure.

Save options select `Authored` or `Cooked`. Cooked capture carries the exact
target profile and omits `EditorOnly` fields unless diagnostic retention is
explicit. Owned per-save overrides may omit objects/properties or supply copied
replacement values without mutating live state; validation rejects foreign or
conflicting entries and hard references to omitted objects.

`EditorOnly` is a serialization policy, not a native-layout switch. Authored
source, import provenance, material graphs/presentation, and source reconciliation
members are additionally guarded by `DURIN_WITH_EDITORONLY_DATA`. Game builds
omit their storage and reflection registration; Editor builds retain them for
authoring and Cook. Cooked runtime properties and payload readers remain intact.
See [editor behavior and data](../../../Development/Build/RuntimeVariants.md#editor-behavior-and-data)
for the build and HeaderTool contract. Diagnostic retention cannot restore
fields that were compiled out of a variant.

`FAssetPackageSaveArgs` contains options shared by synchronous,
asynchronous and batch saves. `SavePackages` follows input order; callers such as
Scene import supply dependency order. There is no root-selection or rollback-policy
parameter in ordinary saves. Clean resident packages may be saved; Dirty controls
which packages the editor chooses to submit, not save admission.

Synchronous, asynchronous, and batch saves share destination admission,
version validation, destination stamp capture, closure encoding,
and physical commit verification. Asynchronous asset saves delegate staging,
commit and finalization to CoreDObject and publish Registry metadata in the
tracked completion. Batches stop at the first failure and never roll
back earlier successful packages. Saving validates the complete new
v12 closure, publishes owned payloads before the main image that binds them,
verifies the stable closure, broadcasts the saved package, and publishes
a revisioned Registry delta. Asynchronous saves clear Dirty once the serialized
bytes are accepted for writing. Publication preserves edits made after submission.
Synchronous and batch saves clear Dirty on physical commit. Set `bKeepDirty`
to preserve the current dirty flag. Ordinary editor asset saves complete synchronously.
Edits made by saved-event
listeners after dirty clearing remain dirty. Failure before authored commit
restores the prior closure and leaves the package retryably Dirty. Registry
failure after authored commit keeps valid bytes, fences the affected path, and
returns `ContentCommittedProjectionPending` for reconciliation.

The private implementation separates stage inputs and failure ownership:

| Boundary | Input and owned state | Failure responsibility |
| --- | --- | --- |
| `AssetPackageOperations.cpp` | Engine capture and submission. The async publication holds the canonical header, destination and participant snapshot. CoreDObject owns the package pins and detached write. | Reject stale async participants; stop batches without undoing completed members. Workers stage only the writer; the operation is released on GameThread. |
| `AssetPackageSavePublication.cpp` | The staged preparation, publication options and expected Registry revision. | The transaction entrypoint revalidates live-state admission. The physical writer owns file recovery; CoreDObject verifies the replacement before releasing backups. Engine fences the affected projection when Registry publication fails. |
| `AssetPackageInspection.cpp` | Immutable package/bulk bytes and mounted identity; inspection outputs. | Inspection remains construct-free and publishes no state. Explicit typed reads delegate value restoration to the load Archive. |
| `AssetPackageLoadArchive.cpp` | Borrowed linker property tags, structured values and load bindings; separate byte-tool reads. | Own Archive traversal and consumption checks; typed byte-tool restoration may resolve external object references. Graph construction and rollback belong to the caller. |
| `AssetPackageCook.cpp` | Source/output identities and immutable closures; relocated buffers and reference mappings. | Return canonical output or an encoding/read failure; no file publication. |
| `AssetPackageLinkerSchema.cpp` | Name fixups and direct property queries against Engine-owned linker tables. | Normalize identities before skeleton construction and reject alias collisions. One property-matching rule serves linker admission and the load Archive; source bytes and live objects remain unchanged. |

The linker loader retains schema admission, skeleton construction, value application
and graph lifetime ownership. Both live loading and private graph preparation use
the same reflection identity preparation before those phases; schema helpers do
not construct objects, publish packages or own load rollback.

The loader follows the Linker/tagged-property boundary: its decoded linker tables
are the sole package schema owner. `FixupSerializedNames` resolves aliases once
before construction, including nested field names and sparse struct value types,
and records original identities as evidence. `FindSchema` and `FindPropertyByName`
query those normalized tables directly; no separate schema index, type cache or
borrowed binding plan is retained. `ResolvePropertyForLoad` is the one reflected
property matching rule shared by linker admission and the load Archive.

Matching results are local to the current field or object's value
and authored-ledger work; none escapes into prepared graphs or resident packages.
Tables stay unchanged
during application. Wire validation and load admission require each value's field
type to match its schema declaration. A failed name fixup leaves evidence output
intact and requires discarding the partially normalized linker candidate.
Current compatible fields take priority over a unique compatible historical route.
Only a missing current field with no historical identity is removable; a known
incompatible identity remains an error. Cooked native fields still require exact
Archive manifest consumption. The load service owns request diagnostics and
callback mutations; the linker transfers only its own compatibility evidence,
without copying or replacing the complete request report.

The load Archive reads property tags and recursive values directly from those
tables through ordinary `Serialize` or `SerializeCooked` dispatch. It owns only
traversal and consumption state; it neither re-encodes values into temporary
field payloads nor copies nested field records. Primitive and text reads use
Core Archive logical read hooks. Raw reads are limited to explicit opaque Bytes
and Byte values. Enum reads preserve canonical unsigned storage bits at the
declared underlying width, including signed C++ enums. Native boolean reads accept
only zero or one in their U8 scalar descriptor; reflected booleans retain Bool
storage. Other primitive kind/width mismatches are rejected without coercion.
Container scopes check indices, duplicate visits and complete
consumption; stored struct fields must be consumed or explicitly removable under
authored compatibility policy. Reference resolution and external BulkData use
the supplied load bindings. Construct-free byte-tool payloads retain their
separate decoder and are not part of this production load path.

The owning loader's `Preload(Object)` clears per-export NeedLoad and routes explicit
`Ar.Preload(Object)` requests; see [object preload](ObjectLoading.md#object-preload).
`FPackageLoadContext::SerializeExport` serves both authored and cooked field dispatch.
Property lookup uses each descriptor's declaring type. Consumption records actual reads;
removable authored fields are skipped by compatibility policy, not premarked
as consumed. Deprecated-field evidence belongs to the active Struct scope, so
nested instances of the same type cannot clear or inherit each other's evidence.
Indexed containers retain child visitation masks because the Archive API permits
indexed traversal rather than requiring a sequential formatter cursor.

Synchronous `SavePackage` returns `bool`. Callers that need diagnostics or commit
effects use `SavePackageDetailed`, which returns `FSavePackageResult` by value.
Asynchronous saves return the same result. `FAssetBatchSaveResult` also records batch progress. The report
stores only optional owning `Error` and independent `Effect`. Absence of an error
means success; an error with an empty message still means failure. There is no
separate write-error enumeration, cached message, or duplicate cause. Success
alone does not describe the resulting content:

| Outcome | Report evidence | Caller interpretation |
| --- | --- | --- |
| Complete synchronous save | No error; `Effect == None` | The full save finished; `None` is not a universal assertion that no writes occurred. |
| Rejection before commit or successful rollback | Error; `Effect == None` | This operation reports no remaining write effect. |
| Ordinary Registry publication failure after commit | Error; `ContentCommittedProjectionPending` | Valid committed bytes remain, with projection fenced for reconciliation. |
| Failed restoration or failed committed-writer finalization | Error; `ContentUncertain` | The business adapter conservatively preserves uncertainty and recovery diagnostics. |
| Later batch member fails | `SavedPackages`, `FailedPackage`, and `Result` | Earlier members stay committed. The failed member can itself have a nonempty `Effect` and need not appear in `SavedPackages`. |

Physical writer reports retain recovery/affected paths as described in
[writer outcome reports](../../ObjectSystem/PackagePersistence.md#writer-outcome-reports).
The Engine effect adapter retains recovery paths and native file-operation facts
as owning error context, and logs failed affected-file paths. It does not expose
those vectors as asset fields. A Registry failure combined with finalization
failure preserves the Registry identity and projection-pending effect; rollback
and finalization errors contribute their domain, code, message and contexts.
Read/encoding rejection contributes its original error with no write effect. These reports do not authorize retries or
promise rollback. Runtime initialization, save-readiness and mutation admission,
byte relocation/reference rewriting and Cook canonicalization return
`std::expected<void, UnifiedError::FError>` instead of publication reports. Encoding
failures cross that boundary through `ObjectPackage::ToError`, preserving an
existing cause. Actual persistence/mutation owners adapt failures into their
completion reports once. Read-only removal validation, reference-store preparation,
revalidation and verification also use
`expected<void, FError>`; they do not manufacture write effects.
AssetTools validation uses bool with optional diagnostics where callers only
stop/report failure; relocation and Fix Up preparation return nullable prepared
objects. Companion queries separately return their ownership data. Save staging
retains only its diagnostic; the completion owner constructs the write report. They do not wrap these phases in write reports. Live capture
failures crossing the encoding interface retain their original owning error,
without a cached formatted-message copy.

Asynchronous callers retain `Tasks::TTask<FSavePackageResult>` from
`SavePackageAsync(Package, Args)`; its result reports
final persistence and Registry disposition. Admission rejection returns a valid
completed task carrying the original error through the same result channel. See
[asynchronous save contracts](AssetCatalogAndMutation.md#asynchronous-save-staging).

Each protected package writer assigns one unique save ID to its main/bulk staging and
backup siblings beside the destination files. Backups serve only that writer's
in-process rollback and are released by finalization. Save preparation does not
recover or delete files abandoned by earlier saves; those files do not reserve
paths for a new save. This is not persistent crash recovery across files.

Import validates and applies its private candidate graph to live memory before
requesting any persistence. Applied packages remain Dirty and NewlyCreated until
ordinary save publishes them. There is no public prepared-save protocol or
import-specific Registry rollback policy. Optional persistence uses `SavePackage`
or `DPackage::SaveAsync`; a save failure retains the imported live graph for retry.

Save fault injection is separate from content parameters, in
`Asset/Testing/PackageSaveTesting.h`. Synchronous calls observe the scoped hook;
asynchronous operations copy it at admission. Callback captures must own what they
need through completion. Scene import captures its hook at import admission and
maps per-package faults to its explicit input sequence; no thread-local scope is
kept across a coroutine suspension.

Load resolves the source-version policy, validates the main/bulk closure and
obtains detached linker tables. It constructs package/export skeletons, follows
hard dependencies, applies values through Archive and restores authored ledgers.
A single in-flight record owns each candidate and its resource registration;
strong pins retain objects even before restored fields reference them. The DFS
completion stack supplies ordering, not a second residency map.

Only internal dependency bindings can return skeletons. `FindResidentPackage`
and ordinary residency enumeration exclude in-flight records; public package and
object loads return `InUse` for incomplete packages. Raw Core object existence is
not an asset readiness guarantee. In-flight records track construction, skeleton
availability, value restoration, PostLoad and failure. Group validation finishes
before PostLoad begins. Completion removes the pending records. Loading restores
Standalone from each serialized export.

Hard-reference cycles form a strongly connected completion group. Every member
restores values before any group graph validation, and every member validates
before the first PostLoad. Dependencies complete before dependents; cyclic
members use DFS completion order, with reverse object order within each package.
All members become publicly ready together. Failure retires incomplete members
and their resources; independent completed dependencies and pre-existing residents
remain valid. Explicit load scopes also record successful dependencies of a
failed root and can release those exact generations normally. Failed candidates
withdraw their exact package registration and become private before releasing
pending-load ownership. Same-path retry does not depend on physical GC, which may
remain deferred by an enclosing operation. Resource retirement remains owned by
the failed load, and late destruction cannot remove a replacement generation's
registration. Cleanup still requests collection to release dead storage at the
next permitted safe point.

Constructors, serializers and graph validators must not publish candidate
references or perform external mutations requiring compensation. Serializers
modify their target and use the supplied reference bindings. Ordinary construction
and restoration guard public live operations; ignored guard failures still reject
the load. `ValidateLoadedObjectGraph` is read-only and runs on fully restored group
values, with cooked/private context. Family source, slot, material, ownership and
RoadNet data rejection occurs at this boundary before initialization notifications.

`PostLoad()` is a void, non-transactional initialization notification. Recoverable
load and publication-preparation gates precede it. Resource compilation/readiness
remains separate from object readiness. A cyclic peer's values are available, but
its PostLoad may not have run. Reentrant public loads may consume ready packages or
complete an independent component; a new component cannot refer back into one
already running PostLoad. Requests for that incomplete component fail `InUse`.
Callback exceptions produce a classified load failure, discard the incomplete
component and restore loader/report state. This cleanup does not compensate
notifications, compilation requests or other external effects already executed.

Internal references use export indices. Cross-package hard imports target an
exact top-level asset; cycles work because skeletons exist before values are
applied. Missing fields keep constructor defaults. Authored fields absent from
a known declaring type are discarded, including fields in nested structs and
containers; dependencies referenced only by discarded fields are not loaded.
A current property or explicit historical route is never treated as removed
when its type is incompatible. Unknown classes or declaring types,
incompatible recursive types, duplicate Map keys, malformed references,
serializer callback rejection, or unavailable loading operations fail the complete load rather
than partially publishing state.

The Engine-private load Archive receives an explicit
`FPackageLoadBindings`: a retained bulk resource and an external-object
resolver. The loader creates these bindings once per package and shares them
across all object reads, for both authored and cooked data. The Archive never
looks up either binding in the live registries itself.
Missing bindings and external resolvers returning no object fail the read;
internal references still use the supplied export table. The ordinary linker
supplies its registered resource and normal load resolver. A private caller can
supply an immutable resource snapshot and private object resolver without
temporarily publishing either. `FPackageLoadContext::SerializeExport` applies
serializer fields only; the caller owns graph construction, dependency lifetime,
rollback and PostLoad policy. Internal phases record failure in their package's
load context; operation boundaries expose the owned diagnostic through their
existing result contracts. Resolver identity and context survive, while recovery
metadata stays with its owner. See
[loading failure ownership](ObjectLoading.md#loading-failure-ownership). Serializer
and struct migration callbacks still execute and require their own admission
before use in isolated preparation.

`PreparePackageGraphs` consumes saved immutable closures on GameThread and uses
those same canonicalization, schema, skeleton, field and authored-ledger phases.
It creates all private skeletons before applying any values, including default
inners, and resolves batch imports against their private package identities.
Only after every package in the batch has restored values does it invoke
`ValidateLoadedObjectGraph` on the candidate objects. Thus a validator can inspect
already-restored referenced objects from later packages in the selected batch.
Failure preserves the caller's previous output and never runs candidate PostLoad.
External imports bind to captured package identities. Missing dependencies require
an explicitly supplied, caller-owned private `FPackageLoadTransaction`; without it the call
fails without loading. Scoped loading requires resident replacement targets so a
recursive dependency load cannot publish one of those targets. The caller admits
ordinary external loading and PostLoad separately from candidate deserialization.
After these explicit loads finish, a live-operation guard covers candidate
construction, field/ledger restoration and final validation. Implicit live loads,
saves, unloads and mutation entry points reject the call; even an ignored rejection
invalidates the entire batch. Callback exceptions return InvalidClosure (allocation
failures return BudgetExceeded) after candidate ownership unwinds.
Graph owners retain exact strong references to their objects and external dependencies
across GC. Active load components and projection fences return Busy; preparation
rechecks fences after disk validation and never clears a fence.

The private transaction records only exact package generations admitted by its
calls, including transitive dependencies. On failure the owning tool drops
candidate graphs, then calls `Unload`; InUse retains the records for retry.
Transaction destruction is not abort cleanup. Reload abort may pass
exact weak target identities to ignore those targets' saved dependency edges, which
may differ from their edited live references. Real live references and dirty/new
state still protect owned packages. Other packages' saved edges retain their normal
protection, and neither transaction ownership nor the exception follows a same-path
replacement. Independent successful dependencies of a failed ordinary request
remain resident with their resources until normal unload or private transaction
cleanup. This rollback protocol is not exposed by public load handles.

The caller must explicitly admit each export class's construction, serialization,
and graph-validation callbacks and hold path admission/edit/save leases. The result is `ValuesPrepared`:
ordinary PostLoad and runtime publication have not run, and loaded migration/version
metadata remains available for the owning resource preparation step. Preparation
revalidates saved closure digests before returning; failure preserves the output
and marks only newly created private hierarchies as garbage without running global
GC. Candidate package/object limits include default inners. The entire batch's
retained main/bulk bytes are checked with overflow-safe subtraction before parsing
or constructing any candidate; per-package storage limits cannot replace this
aggregate check. Additional dependency
load budgets and decoded/scratch/runtime byte accounting remain the caller's
responsibility. Graph ownership and destruction
stay on GameThread. This is an internal deserialization boundary, not a public
reload admission or success result.
`FPackageGraphPrepareResult` owns a typed reason, the affected package identity,
admission/budget context, and an optional structured `Cause` from reader, resource,
graph-validation or asset boundaries. Failed preparation does not replace the
caller's prior candidate set. Preparation retains the cause without a duplicate
formatted message. Reload carries that cause into its diagnostic while retaining
its own status, stage and package identity. `FormatPackageGraphPrepareError` and
`FormatPackageReloadDiagnostic` format causes at presentation boundaries without
retaining candidate objects or complete asset operations.

## Saved Package Reload

`ReloadPackages` is the public GameThread recovery boundary for authored
Texture2D, VolumeTexture, Material, MaterialInstance, MaterialParameterCollection, and material-function
interface implementations. Function candidates validate their bounded detached
closure before replacement; committed function replacements invalidate loaded
callers through the existing material edit scheduler. Collection candidates
validate their layouts before publication. The native material replacement
participant rebinds instantiated World collection states atomically, validating
their membership/version/snapshot before commit; failed preparation leaves their
references unchanged. Post-commit collection notification refreshes snapshots and
loaded material owners while preserving World parameter overrides. Requests are
deduplicated by resident package identity and bounded by package, object,
reference-slot, retained-CPU, and candidate-GPU limits. Newly created packages,
cooked runtimes, missing saved files, unregistered top-level classes, projection
fences, active loads, and non-idle native participants reject without clearing
Dirty or changing residency.

The coordinator snapshots and validates every saved main/bulk closure, admits
external dependencies through one exact-identity load scope, creates all private
graphs, runs family PostLoad/runtime preparation on those private objects, and
revalidates the complete disk digests. Texture preparation finishes selected CPU
compilation through the asset compiling manager, validates installed data, waits for pending
uploads with a generic render-command fence, and validates allocations before
publication. Failed compilation rejects replacement without an implicit retry;
headless preparation requires only valid CPU data. It then prepares one
`FObjectGraphReplacement` across the batch. Its final referencer scan and
registration/reference commit occur in one GameThread call, so a failure in a
later package cannot publish an earlier package. Strong references are rewritten,
weak handles retain generation safety, soft paths remain unchanged, and unrelated
referencer packages are not dirtied. `FObjectReplacementMap::Build` returns
`std::expected<void, FObjectReplacementMapError>` with typed reasons, the failing package index,
budget counts, and owned object/type identities. Failed construction preserves
the previous mapping. The graph coordinator keeps its own failure code/reason
and retains owned Map/property/container causes until a presentation caller
formats them.

The returned operation remains `Pending` only while the committed old graph waits
for participant retirement. Callers keep it alive and use `Poll` or `Wait`; only a
successful retirement reports `Succeeded`. Prior to commit, cancellation and all
structured failures preserve the old graph. After commit, dependency-release
diagnostics do not masquerade as rollback because the new graph is already the
registered generation.

The public Reload request contains packages, participants, budgets and cancellation.
Its result exposes status, a common failure category, stage/package/object context
and an owned message. Internal reason codes are not a public recovery protocol.
Editor consumers use `FormatPackageReloadDiagnostic` at display time; callers do
not replay recovery based on diagnostic text. The coordinator retains candidate
cleanup and post-commit dependency handling.

Optional `FPackageReloadDiagnosticDetails` attachments own family-specific values.
The common Reload header does not include Material compiler types.
`Materials/MaterialPackageReloadDiagnostic.h` defines the Material attachment:
function preparation retains every program diagnostic, and failed compilation also
retains its compile-status snapshot. Copies of results and resource receipts share
immutable details; they keep no candidate objects alive merely to explain a failure.
Resource receipts accept an owned diagnostic only while pending, reject a failure
with neither a message nor details, preserve the first terminal transition, and
return a locked copy through `GetFailure`.

Deterministic fault injection lives exclusively in
`Asset/Testing/PackageReloadTesting.h`, under `Durin::Testing`.
`FScopedPackageReloadFault` observes synchronous preparation, never the noexcept
commit. Nested scopes restore the prior hook, including exception unwinding;
leaving the scope removes the hook from later requests. Production requests do
not carry fault callbacks or fault-point enums.

## Construct-Free Inspection And Mutation

Engine inspection consumes validated linker tables and projects immutable
objects, fields, recursive values, hard/soft references, and BulkData storage
descriptors without constructing the inspected classes. It loads no dependency,
invokes no serializer or `PostLoad`, changes no dirty state, and never publishes
files. Texture and other asset-family inspectors add semantic interpretation
outside this package boundary.

Mutation tools use Registry package edges to select candidates, then open only
those requiring exact inspection. Rewrites operate on detached linkers, preserve
untouched values, rebuild Registry metadata, validate the exact output closure,
and enter bounded artifact publication. No persistent occurrence route,
display path, or legacy value cache exists.

Relocation, asset rename, Fix Up, and deletion policy belong to
[Asset Catalog And Mutation](AssetCatalogAndMutation.md). Cook reachability and
publication belong to [Asset Cooking and Publication](../Build/Cooking.md).

## Compatibility And Canonical Resave

Schema evolution follows the [Archive version policy](../../ObjectSystem/Versioning.md#archive-version-context)
and the load rules above. Wire validation checks the entire package before
applying that policy; malformed bytes are not excused by an unknown field name.

Discarded fields are omitted from live values and authored override ledgers.
`FAssetLoadReport::DiscardedFieldCount` reports the number of skipped field
occurrences, and the package recommends canonical resave without becoming
Dirty. Loading does not rewrite source bytes; the next explicit save emits only
the current schema. Construct-free inspection retains an informational
`UnknownField` finding for removed authored fields without marking the package
incompatible. It does not instantiate objects or discard bytes on disk.

The read-only `AssetMaintenance` compatibility probe freezes registered schema
identity, invokes Runtime's construct-free schema inspection, and reports
canonical identity/deprecated-route evidence with stable physical offsets and
fingerprints. It constructs no `DObject`, loads no dependency, invokes no
callback, and writes no authored file. The Editor compatibility window and
`DevTool asset check` consume the same deterministic records.

Canonical resave writes v12 through ordinary saving and accepts supported-format
inputs. Planning captures exact package identity, main/bulk fingerprint,
format, entry kind, residency, Dirty conflicts, compatibility, and evidence.
Apply revalidates the fingerprint, loads through the ordinary version-dispatched reader when
required, waits for family-owned save-readiness recovery, and publishes through
`SavePackages`. Verification rereads the exact v12 closure and
requires compatible current-format output with no remaining selected evidence;
failure restores the prior closure and Registry state. Project batches stop at
cancellation but do not claim project-wide atomicity.

User-facing resave steps are in
[Canonical Resave](../../../Editor/Guides/CanonicalResave.md).

## Related Documentation

- [Asset Catalog And Mutation](AssetCatalogAndMutation.md)
- [Asset Data Lifecycle](AssetDataLifecycle.md)
- [Package Bulk Data](../../ObjectSystem/BulkData.md)
- [Versioning](../../ObjectSystem/Versioning.md)
- [Serialization](../../ObjectSystem/Serialization.md)
- [File I/O](../../Core/FileIO.md)
- [Content Version Control](../../../Development/VersionControl/ContentVersionControl.md)

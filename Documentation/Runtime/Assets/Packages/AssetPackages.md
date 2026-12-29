# Asset Packages

Summary: Define asset identity, canonical DAST packages, runtime residency, loading, and inspection.

Modules: Core, AssetRegistry, Engine, CoreDObject, AssetMaintenance, AssetTools

Last reviewed: 2026-12-29

Durin object assets are stored as versioned DAST packages. A package is a
residency and persistence container with zero or more independently addressable
top-level assets. Every direct persistent export is a top-level asset; its
descendants use the ordinary Outer hierarchy. Outer defines structural
containment and object paths, but is not by itself a GC strong reference.

## Runtime Bootstrap

The host calls `InitializeAssetRuntime` with the final Authored or Cooked
configuration before `InitializeDObjectClasses()` registers reflected types and constructs CDOs.
The singleton starts with requests closed; its construction does not initialize
the runtime. First initialization installs configuration without accessing
reflected classes or loading default assets. In the Cooked domain it first
publishes the catalog and references from the registry index bound by the
Cook manifest. Startup verifies the index and records each package's digest
and extension. Cook publication and Game Export check for conflicting main
files. Cooked startup and loading use the registered path and ignore unlisted
alternate files. Authored discovery continues to check both extensions. A missing or modified
package is reported on disk load, and a resident lookup reuses the loaded object.
Missing manifests, changes since configuration, and missing or corrupt indexes fail startup.
Default material and game preload services remain later Engine responsibilities.

Startup CDOs may synchronously load static assets in the selected domain.
Asset lookup requires a published catalog. Authored catalog discovery remains
in project initialization; cooked manifest admission happens during bootstrap
so early CDO loads have the final cooked identities. Cooked fixtures use the same manifest and index contract. Default-asset preload remains
later Engine work.
Canonical intrinsic and generated type identities are published before default
construction. Constructors must not depend on a World, initialized rendering,
or deferred callbacks to
establish their defaults. Package graph construction and restoration retain the
guarded-load restrictions below; startup admission does not permit implicit
loads from those protected callbacks.

Running initialization is idempotent for identical configuration and rejects
replacement. Shutdown closes admission, drains asynchronous work and retires
file resources. Live references still keep packages alive. Restart returns
`InUse` while packages from the previous runtime are live. Hosts own final
collection as described in [Asset Residency](AssetResidency.md).
Shutdown before initialization or after completed shutdown is safe.
Configuration queries retain the last successful configuration after shutdown.
Standalone asset tools and Engine-backed test
hosts initialize explicitly; CoreDObject-only hosts remain Engine-independent.

Package and asset path identity compares case-insensitively through FName;
GetView, GetAssetName and string output preserve display spelling. Case-only
editor rename updates that spelling while retaining identity equality.

## Public Capability Boundary

Persistent metadata consumers include `AssetRegistry/Catalog.h`,
`AssetRegistry/References.h`, and `AssetRegistry/Scan.h`. Engine exposes narrow
capabilities. Use `Asset.h` for resolution, residency, loading and cooked payload
reads, `Asset/Mutation.h` for exact mutation and `Asset/PackageSerialization.h`
for serialization and saving. Use `Asset/PackageInventory.h` for byte
validation and validated disk metadata, and `Asset/References.h` for exact reference queries. Asset creation,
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
  DAST v19 reads and writes, generic live graph capture, package persistence,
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

`FPackagePath::GetPackageId()` derives a [stable logical ID](../../Core/FileIO.md#logical-package-ids)
without growing the path or requiring a mounted source. Renaming a package
changes its ID unless only ASCII case changes. Saving new bytes leaves it
unchanged. The cooked index derives IDs from existing manifest paths and
retains each path alongside the digest and extension. Duplicate identities
and collisions reject the index before publication. Lookups also check the
path. DAST and the manifest continue to store their existing path data.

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

Keep `FPackagePath` extension-free. Use `PackageFiles` to resolve the mounted
stem against both `.dasset` and `.dmap`. Two main files at one stem conflict
even if a cached record names one of them. Fail the operation and resolve the
conflict before retrying. `PackageFiles::FindExisting` reports missing files,
conflicts and I/O errors separately. Use `Destination` for pure path construction.
Use `ExistingOrDestination` for previews and creation checks that supply an
explicit extension when both files are absent.

A package admits at most one top-level World and may contain other assets.
The package tracks the World directly. `FindTopLevelAsset` uses the shared
Outer and name index, including for a prepared package queried directly.
`GetTopLevelAssets` builds a borrowed view from the package’s direct children,
excluding templates, transient objects, garbage and unreachable objects.
It sorts by full display name on demand and reuses the result. Release the
view before export changes, renames or a GC safe point.

`PackageExtension` selects `.dmap` for `ContainsMap` without `CookGenerated`,
including streaming maps. All other packages use `.dasset`. A mismatched
filename fails validation. Content Browser uses the whole live package for
unsaved rows and the selected export for transfer to a fresh package.
When a World moves, the save transaction retires the previous main file only
if its digest matches the owned image. External BulkData uses the stable sibling
`.dbulk`. The file does not select an asset: top-level names are serialized
explicitly, and inner objects append a colon plus their relative Outer chain,
for example `/Game/Objects/Test.Mesh:Root.Component`.

The mounted `FPackagePath` is part of package validation. DAST includes that
identity in its canonical name table, and every header, complete-read,
inspection, mutation, relocation, Cook, and admission call supplies the exact
identity expected for the physical file. Moving a package therefore requires a
canonical rewrite preserving the source version; a caller cannot validate the same bytes under an
arbitrary path.

A full read supplies both the Linker tables and Registry metadata. Catalog
admission derives its header from the validated package under the same read
access. Exact reference queries traverse the validated Property Tags directly.
Editor repair loads and saves authored objects through ordinary persistence.
Cook validates the external bulk closure when remapping package references.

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

`LoadPackage(FPackagePath)`, `LoadObject` and streamable handles use the same
package request service. On a cold miss, a synchronous caller starts or joins
the resolved root and flushes its request ID. This follows UE's
`LoadPackage`, `LoadPackageAsync` and targeted `FlushAsyncLoading` sequence.
No manager or handle is required for a bare load.
See [pump and backend limits](AssetStreaming.md#pump-and-backend-limits).

Background requests predict hard dependencies from the catalog snapshot,
including external redirect destinations. Predictions can overlap root
preparation. Predictions alone never gate application. The linker selects
[imports during admission](ObjectLoading.md#binding-ownership). The runtime
resolves redirects once for both scheduling and binding. A retired reflected field
contributes no imports. A native field with the same spelling retains its
own dependencies.
Missing authored names absent from the catalog fail if
the archive consumes the reference. A scheduled dependency's read or load
failure still fails the request. Refresh the catalog after replacing files
externally so the next request budgets the current generation.

Direct requests and imports share in-flight execution. Outstanding consumers
temporarily retain published exports. On failure, current importers receive
the cause with their own context. Later requests can start a new load.
An admitted import can bind a private skeleton before the target publishes.
Ordinary lookup cannot see it. Explicit archive preload restores a referenced
export when its values are required.
A nested public load from `PostLoad` has its own request.

`LoadObject(FSoftObjectPath)` resolves an exact top-level asset or descendant,
follows asset-level redirects and reuses the exact live object when available.
Only a missing target needs the owning package to load or restore its exports.
No load API derives an asset name from a package leaf, and a catalog
miss never guesses a filename.

Synchronous `LoadPackage` and `LoadObject<T>` return nullable pointers. The ordinary
`LoadObject<T>(Path, Flags)` overload warns once on failure unless `NoWarn` or
`Quiet` is set. The object diagnostic overload and `LoadPackage` leave presentation
to the caller. The optional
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
graphs. During normal operation the package garbage notification retires
its loose resource. Runtime shutdown also drains outstanding file resources.

Editor code uses `DPackageTools::UnloadPackages` from
`PackageTools.h` for synchronous checked unloading.
The batch reports whether candidate packages actually left the resident set and supplies
diagnostics for unsaved or referenced packages.

Use the loaded object's path and class for its current identity. Registry
resolution owns redirect history and catalog revision. Streamable handles expose
the first error alongside progress and completion counts.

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

The DAST codec decodes tables without constructing objects. The package
loader admits dependencies and binds exact imports before serialization.
A missing binding cannot start another package load. Failure discards
unpublished candidates without unloading already committed dependencies.
See [object loading](ObjectLoading.md#package-event-graph) for
construction, validation and publication ordering.

Editor tools can unload a batch of packages, explicitly discarding unsaved edits
when requested. GC restores editing flags on surviving objects. The batch result,
partial-package behavior and Cook rollback rules are defined in
[Asset Residency](AssetResidency.md).

## Reference Model

Choose a reference by ownership and loading behavior:

| Type | Persistent meaning |
| --- | --- |
| Reflected `TObjectPtr<T>` | Hard package dependency. It loads and retains the target, participates in GC, blocks unload, and blocks deletion outside the deletion set. |
| Reflected `TWeakObjectPtr<T>` | Non-owning at runtime. Ordinary saves reuse existing object indices. Cook and shared logical roots can require imports. Use `Transient` to omit the field from authored and cooked packages. |
| Reflected `TSoftObjectPtr<T>` | Typed exact-object identity without eager loading or retention. It persists an authored `FSoftObjectPath` and keeps only an invalidatable weak runtime cache. |
| `FPackagePath` or path string | Service-defined package identity whose owner specifies persistence, move, and load behavior explicitly. |

Persistent weak fields share the DAST object index and expected class with
`TObjectPtr<T>`. Expired and transient targets write null. An ordinary save
uses an existing export or an exact import from the completed table. Importing
another object in the same package is insufficient. A missing index writes
null without changing the live weak handle or creating a soft dependency.

Cook harvests live weak targets like hard references. An ordinary save also
does this for external exports sharing a logical root. Supply
`ExternalPackageRoots` on the save or serialization options to associate
each external top-level export with its owning root, such as a World.
Descendants inherit the binding. Unbound exports use their own top-level
object. Streaming two levels together does not establish a binding.
Cooking a reloaded package cannot recover a weak target previously saved as
null. Use a soft path when the target needs independent persistent identity.

The loader resolves the index and assigns a new weak handle. Slot indices and
generations never enter package bytes. Reference indexing, Cook, redirect
fixup and missing imports follow the same rules as other object indices.
The reflected field determines GC ownership after load. A weak handle that
expires cannot reload a target by path.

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
DAST magic, identity, format and object-stream versions. The Registry cache
header pairs its own schema version with `DastFormatVersion`.

### Tagged Package Codec

CoreDObject checks the DAST tag and `DastFormatVersion` before reading the
remaining summary. File fingerprints verify the header without decoding
objects. Schema inspection reads the main image once through its byte source.
Ordinary saves, Cook, reference rewriting and relocation emit the same format.
Each export has a counted reflected stream followed by a counted native
stream. The export directory bounds both streams and stores the baseline.
Each stream sorts tags independently. Nested struct tags use the high bit
of the provenance byte for native ownership. The remaining bits encode
override intent independently of ownership.

Each property at any level writes the declaring owner and field as nonzero
package name indices, then the type description, provenance byte and value.
Tags sort by exact owner and field bytes. A nested owner must match the
enclosing Struct. A type is a preorder sequence of nodes. The low six bits
encode one plus the value kind and the high two bits encode the number of
ordered child nodes. A Struct, Enum or reference carries a name index.
Structs carry a native version (zero if unspecified), enums their backing
kind, fixed arrays their dimension and intrinsics their layout code.
Name indices and numeric parameters use unsigned varints. Arrays and maps
supply child types even when empty. Values omit the redundant kind byte.
Struct map keys use canonical member order for their field ordinals.

Struct types have no member parameters. Each recorded member carries its
own tag, including in sparse deltas. The codec validates recorded shapes,
bounds, ordering and uniqueness. Checking absent required fields needs the
matching live layout.

### File Summary And Tables

The 136-byte little-endian `FPackageFileSummary` starts with fourteen
uint32 fields in order. These hold the DAST tag, version 19, main file size,
offsets of Registry, Imports, Exports, Values, thumbnail table and images,
external bulk size, export count, package flags, projection (0 authored,
1 cooked) and dependency offset. Names start at byte 136. Zero thumbnail
offsets indicate absence. The physical order after Registry is Imports,
Exports, Dependencies, Values and optional thumbnail table and images.

Five XXH3-128 digests follow, low word first. The external bulk digest covers
the raw companion. The directory digest covers [ImportOffset, ValuesOffset).
The thumbnail table has its own digest. Absent companions and thumbnail
tables use zero digests. The saved hash covers [0, 104) and [136, EOF).
The header digest covers [0, 120) followed by Names and Registry.
Cook discovery verifies the saved hash and actual bulk contents before reuse.

The thumbnail directory stores the count and sorted package-relative export
paths, image dimensions, relative byte offsets, lengths and XXH3-128 digests.
An empty image has zero dimensions and length. Image ranges cover the payload
contiguously. An editor can read the front matter, directory and selected image
ranges through `ObjectPackage::LoadThumbnailsFromPackage` without loading a
package object. Missing names are omitted from a successful result. Capture omits discarded exports and
omits the table and images when cooking with editor-only data filtered.

Each export stores a 32-bit object flag mask after its Outer index, then
the class-default byte, relative dependency and value offsets, reflected
byte count and a digest over the entire export value range. The next row
or section end determines the end of each range.

Complete main-image reads verify the header and then the saved hash before
parsing the directory or decoding values. The saved hash covers the directory,
exports and thumbnails, including the stored range digests. A mismatch in
these bytes reports `SavedHash`. Complete reads do not recompute individual
range digests. A producer that regenerates the saved hash with stale range
digests can therefore pass a complete read and fail a partial read.

Directory-only reads always check the header and directory hashes, even
when passed the entire file. Independent export reads use
`FExportRange::Verify` on the exact slice. Selective thumbnail reads check
the header, thumbnail table and each requested image. The raw disk fingerprint
for save conflicts and cooked manifests includes both summary digest fields
and remains separate from the saved hash.

The writer records hard references as it writes their final package indices.
Null references contribute no entry. Authored dependencies identify a target
and field route, including native or reflected members and container sides.
Repeated uses at different positions on the same route collapse to one entry.
Cooked dependencies omit self references and group unique targets by execution
order. Only Create/Serialize may currently contain entries. Outer relationships
come from the export table.

Both full and metadata payload reads look up each reference in the export's
sorted directory slice during decoding. Each declared entry must occur at
least once and every dependency must be declared. Directory-only reads cannot
check payload agreement. When creating a new Cook save plan, Engine reads
the emitted directory after remapping imports. It requires the set of package
paths targeted by import commands across all exports to equal the hard list
in the front matter. Local exports, soft references and build inputs add no
edges. The manifest-bound registry carries that list, including for reused
outputs. [Asset Residency](AssetResidency.md) defines loadable
flags.

Discovery stops at `ImportOffset`. Only the summary, Names and Registry
are needed for catalog queries. Default bounds are 16 MiB
for front matter, 1 GiB each for the main and external bulk images, 1,048,575
table entries or container elements, 1 MiB strings, and value depth 64.

Registry records the package identity and a canonical list of top-level asset
records. Each record binds an export id to `FTopLevelAssetPath`, class, and an
optional exact `FSoftObjectPath` redirect destination. Shared sorted
hard/soft/searchable lists and a separate sorted build dependency list follow.
The Registry ends with sorted unique export class name IDs and the custom
version count and records. Full decoding checks the class list against Exports.
Build dependencies create no runtime imports. Each top-level record carries
optional primary ID and bundle data followed by a uint32 tag count and
length-prefixed key/value strings in strictly increasing UTF-8 key order.
The header digest covers these tags. Readers reject duplicate names,
empty values and invalid keys within the existing header and string bounds. The rebuildable AssetRegistry
cache schema is 9. See [Primary Asset Management](PrimaryAssetManagement.md). No package class, redirect, or
main-export id exists at package level.

The writer orders top-level paths by serialized bytes and uses the final export
IDs. It sorts and deduplicates each dependency and searchable-name list by name
ID. The same traversal supplies the optional in-memory Registry result, including
the external bulk size and digest. Primary asset IDs use a single colon as the
separator. Both writer and reader allow up to 65,536 bundles per asset and
65,536 paths per bundle.

### Asset Registry Tags

Top-level objects supply descriptive metadata through
`DObject::GetAssetRegistryTags`. Ordinary capture, live queries and rename
events collect fresh maps. The context ignores None, replaces duplicate
names and removes a name when given an empty value. Use the complete name
including its numeric suffix for storage. Providers should use existing
object state without loading assets or triggering builds.

The captured map accompanies the save snapshot through encoding and
publication. A later live edit does not change the on-disk tags of an
in-flight save. Bounded scans and the Registry cache restore the same
`FAssetData::TagsAndValues`. `FindTag` borrows a value from that asset
record. Tags do not declare references. Cook strips generic tags.
The codec handles [persistent package flags](../../ObjectSystem/Versioning.md#authored-package-policy)
separately from public asset tags.

Textures, static meshes and material interfaces publish `AssetImportData` as a
compact JSON object mapping canonical roles to retained hints. The map
omits hashes, labels and byte counts. The existing 1 MiB string and 16 MiB
header limits apply. An oversized tag fails package writing instead of
publishing a partial source list.

Texture `Dimensions`, `SourceFormat` and `SourceMips` describe authored
source data. Cube details query the selected on-disk asset by full path,
using its source layout, original size, output setting and panorama options.
No derived data build or package read is required. Physical storage remains
a separate query.

### Defaults And Version Policy

Ordinary `SavePackage(Package)` writes v19 deltas against paired class/default
subobject values. `SavePackage(Package, {.Mode = EPackageSaveMode::Complete})` and
`FAssetPackageSerializationOptions::Mode` explicitly select complete snapshots.
Bundle saving propagates the same selection; cooked saves always emit complete
values. A failed Delta save reports its reason and preserves the selected mode.

Baseline tags, inherited Struct defaults, whole-container replacement, Forced
intent, and explicit hard references follow
[Default-relative tagged properties](../../ObjectSystem/Serialization.md#default-relative-tagged-properties).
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
the package summary, canonical names, interned tag types,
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
and soft references, bytes, and BulkData. Exports and nested Struct values use
the same `Properties` sequence of `FPropertyTag`. Each tag carries declaring
type, field name, an [interned property type](../../ObjectSystem/PackagePersistence.md#property-type-identity),
implicit/explicit/forced provenance and a detached value.
[Detached container storage](../../ObjectSystem/PackagePersistence.md#detached-container-storage)
uses packed numeric rows or explicit child nodes according to the tag type.
A sparse Struct can omit earlier fields without shifting the type
or provenance of any remaining field.

Map entries are ordered by CoreDObject's
canonical logical key token; insertion order and hash-table history cannot
change package bytes. Floating NaNs use canonical bit patterns while signed
zero and infinities retain their exact bits.

The writer collects names and custom versions and remaps package
indices before encoding. It orders properties, struct fields and Map keys
while writing Values. This traversal also assigns external BulkData offsets.
The writer then emits Registry with the final external extent and digest.
Late discovery, duplicate identity, invalid topology, unsupported
value kinds, malformed UTF-8, noncanonical order, arithmetic overflow, or a
limit failure aborts without replacing either output. Identical logical input
and identity produce byte-identical main/bulk output.

`ReadPackageRegistry(...)` validates only the declared front matter and
physical main/bulk extents before publishing package-level metadata.
`ReadPackage(...)` and `ReadPackageMetadata(...)` populate `FLinkerTables::Metadata`
directly. The same `FPackageMetadata` type serves standalone scans and
normalized save results. The summary supplies the discovery extent, export
count, bulk extent and bulk digest.
Inspection and ordinary loading consume these facts without rereading
the header. Each reference edge
shares the source image fingerprint computed once for the traversal.
`ReadPackage(...)` validates the complete main image and exact external
segment into a detached linker model. It checks tables, indices, topology,
types, values, header and saved hashes, range placement, complete
consumption, canonical table/field/key order, numeric ranges and NaN representations,
Struct baseline context and reference closure before replacing its output. These
constraints are checked directly while decoding; reading never invokes the writer.
The default `EExternalBulkPolicy::Load` copies external payloads into linker values.
`ValidateOnly` runs the same range, padding, per-field hash and segment digest
checks, retaining only external descriptors. No input view escapes the call.
`ReadPackageMetadata(...)` uses the same main-image checks without reading external
payload bytes, retaining the supplied external extent and digest binding instead.
Both readers can return bulk entries in serialized order. They publish
the entries with the tables after successful decoding. The entries describe
the original image and are never cached on mutable linker tables. A caller
that omits this output pays no directory allocation cost.

`ReadPackageMetadata` can also return the estimated retained byte count on
success. The reader accounts for linker and container capacity, string
capacity, registry tags and bundles, and retained editor thumbnails. Each
nested value contributes its direct storage when added to its parent.
Packed arrays contribute their byte buffer once, excluding temporary scalars.
The estimate describes the original decode. It excludes the main image,
external payloads and the optional bulk directory. Engine applies the
[streaming budget](AssetStreaming.md) separately.

Ordinary loose loads use this metadata path. They check layout and bind a
resource, then verify each requested field against its stored hash. Unread
fields, padding and the whole segment digest remain unchecked until a full
audit. Explicit catalog admission, prepared reloads and Cook verification
retain complete closure checks.
Encoding validates its detached input and publishes the writer result directly;
it does not parse the freshly generated bytes again. Canonical round-trip
comparisons belong to contract tests, including resigned malformed-input sweeps.
Registry reads additionally validate the caller's mounted package identity. Both
readers publish owned results without retaining input spans. Neither constructs a
`DObject`, resolves dependencies, invokes callbacks, or writes files.

The public package writer and readers return `FPackageWriterResult` or
`FPackageReaderResult`, with success derived from the typed failure category.
Each failure retains a specific reason and an owned logical path or subject. Summary, Linker, canonical Map-key and
writer failures are formatted where they are produced, preserving their details
without retaining another operation result. A recorded inner value failure survives the outer
property decoder. `FormatPackageError` owns codec prose; Engine and Registry
adapters format explicitly while their outer result contracts remain separate.

### BulkData Closure

Each `BulkData` value carries its own descriptor and either inline bytes or
a range in the raw `.dbulk` sibling. Registry binds the complete external
segment. Placement,
alignment, padding, and digest rules are defined by
[Package Bulk Data](../../ObjectSystem/BulkData.md#dast-authored-placement).
Payload bytes remain opaque to the package format; asset families own their
schemas, interpretation, and [data lifecycle](AssetDataLifecycle.md).

## Production Save And Load

Engine passes its save policy to CoreDObject.
[Package harvest and export writing](../../ObjectSystem/Serialization.md#package-harvest-and-export-writing)
use the live serializer to collect schema and dependencies, then emit selected
tags into the detached linker. `WritePackage` encodes that linker without
dereferencing the live graph.

CoreDObject walks the package in depth-first order once. PreSave, harvest and
export writing share that order. Filtering compacts the
selection and updates displaced IDs in the same reverse index. Only the first
omission requires retaining a separate copy of the original membership.
Array, name or reachability changes trigger an ordered membership check so
unrelated object creation can proceed. Canonical linker ordering is independent
of these capture IDs.

Cook follows internal references from each selected asset and retains the
Outer chain of each target. It repeats discovery only when pruning removed
objects that could have contributed imports, bulk data or custom versions.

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
asynchronous and batch saves. `SavePackages` drives `FAssetSaveBatch` to completion.
The batch pins its inputs and preserves report order. It stages up to eight
operations concurrently within the shared limits. Each package has its own write result.
Input order, hard references and failures of other members do not change
that result. A successful save provides no guarantee that referenced packages
were also persisted. The caller owns production dependencies.
`FirstFailure()` skips cancellation. `Succeeded()` requires every member
to succeed, so a canceled batch can have no write error and still be incomplete.
There is no root-selection or rollback-policy
parameter in ordinary saves. Clean resident packages may be saved; Dirty controls
which packages the editor chooses to submit, not save admission.

Synchronous, asynchronous, and batch saves share destination admission,
destination stamp capture, closure encoding and physical commit verification.
CoreDObject emits Registry metadata during encoding. Save admission
never infers the on-disk format from a Registry record.
Asynchronous asset saves delegate staging,
commit and finalization to CoreDObject and publish Registry metadata in the
tracked completion. Completed writes survive cancellation and failure. Saving validates the complete new
v19 closure, publishes owned payloads before the main image that binds them,
verifies the stable closure, broadcasts the saved package, and publishes
the captured package metadata through `AssetsSaved`. Asynchronous saves protect edits by clearing
Dirty at submission or while a captured snapshot waits for capacity.
A synchronous single save clears Dirty on commit. Set `bKeepDirty` to preserve
the current dirty flag. Edits made by saved-event
listeners after dirty clearing remain dirty. Failure before authored commit
restores the prior closure and leaves the package retryably Dirty.

The private implementation separates stage inputs and failure ownership:

| Boundary | Input and owned state | Failure responsibility |
| --- | --- | --- |
| `AssetPackageOperations.cpp` | Engine capture and submission. The async publication holds the captured header and destination. CoreDObject owns the package pins and detached write. | Recheck the resident package and destination mapping; report individual outcomes. Workers stage only the writer; the operation is released on GameThread. |
| `AssetPackageSavePublication.cpp` | The staged package and validated header. | Rechecks admission before commit, verifies the replacement, finalizes the writer and notifies the Registry. |
| `AssetPackageInspection.cpp` | Package and companion bytes with mounted identity. | Validate bytes or return metadata, export identities, bulk descriptors and reference edges without constructing objects. |
| `AssetPackageLoadArchive.cpp` | Borrowed linker property tags, structured values and load bindings. | Own Archive traversal and consumption checks. Graph construction and rollback belong to the caller. |
| `AssetPackageCook.cpp` | Source/output identities and immutable closures; relocated buffers and reference mappings. | Return canonical output or an encoding/read failure; no file publication. |
| `AssetPackageLinkerSchema.cpp` | Name fixups and direct property queries against Engine-owned linker tables. | Normalize visited identities and reject alias collisions. Linker admission and the load Archive share one property-matching rule. |

The linker loader retains schema admission, skeleton construction, value application
and graph lifetime ownership. Both live loading and private graph preparation use
the same rules for reflection identities. Schema helpers leave construction,
publication and rollback to the loader.

The linker resolves aliases for owners, names and types of visited tags.
It records original identities and rejects collisions within a tag sequence.
[Schema admission](ObjectLoading.md#binding-ownership) stops at removed authored
fields. Stored descendants still undergo structural decoding. Redirects replace handles along
changed type paths while other linkers retain their original types. Inspection
and loading share the stored type signature formatter. `ResolveTag` uses current
reflection and the stored property tag for admission, application, dependency
filtering and override restoration. A failed name fixup requires discarding
the partially normalized linker candidate.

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
the supplied load bindings.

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
Asynchronous saves return the same result. `FAssetBatchSaveResult` also records batch progress. Each result carries an optional owning `Error` and physical write `State`. An error with an empty message still reports failure.

| Outcome | Report evidence | Caller interpretation |
| --- | --- | --- |
| Complete synchronous save | No error, `Committed` | Both content and catalog are current. |
| Rejection before commit or successful rollback | Error, `NotCommitted` | The previous content remains in place. |
| Failed restoration | Error, `RecoveryRequired` | Retained backup paths identify the files to recover. |
| Failed backup cleanup after commit | Error, `Committed` | Valid content remains committed. The result retains backup paths. A cleanup error alone does not fence the package. |
| Batch member fails | `Outcomes` | Earlier members stay committed. Check the failed member’s physical write state. |

Physical writer reports retain recovery/affected paths as described in
[writer outcome reports](../../ObjectSystem/PackagePersistence.md#writer-outcome-reports).
Capture and encoding errors retain their original identities. Runtime initialization, save-readiness and mutation admission,
and Cook canonicalization return
`std::expected<void, UnifiedError::FError>` instead of publication reports. Encoding
failures cross that boundary through `ObjectPackage::ToError`, preserving an
existing cause. Actual persistence/mutation owners adapt failures into their
completion reports once. Read-only removal validation, settings preparation,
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
or `FAssetSaveBatch`; a save failure retains the imported live graph for retry.

The [package event graph](ObjectLoading.md#package-event-graph) owns
loading order and public visibility. Compatible requests join the same load.
Private bindings can resolve skeletons before ordinary lookup sees them.
The loader restores Standalone per export. Saving a claimed package fails
with `InUse`.

Cycle peers finish restoring values before group validation. Every member
validates before the first PostLoad. Callbacks that need another object's
initialization use `ConditionalPostLoad` without relying on traversal order.
All members become publicly ready together. Failure retires incomplete members
and their resources; independent completed dependencies and pre-existing residents
remain valid. Explicit load scopes also record successful dependencies of a
failed root and can release those exact generations normally. Failed candidates
withdraw only registrations they created. Partial packages regain visibility
with their original objects and disk membership intact. Same-path retry does not depend on physical GC, which may
remain deferred by an enclosing operation. Marking the published package as
garbage retires its loose resource. Late destruction cannot remove a replacement
generation's registration. The host schedules collection of the discarded objects.

Constructors, serializers and graph validators must not publish candidate
references or perform external mutations requiring compensation. Serializers
modify their target and use the supplied reference bindings. Ordinary construction
and restoration guard public live operations; ignored guard failures still reject
the load. `ValidateLoadedObjectGraph` is read-only and runs on fully restored group
values, with cooked/private context. Family source, slot, material and ownership
checks run at this boundary before initialization notifications.

`PostLoad()` is a void, non-transactional initialization notification. Schema and graph checks
precede it. Cancellation or a generation change can still prevent publication. Resource compilation/readiness
remains separate from object readiness. A cyclic peer's values are available, but
its PostLoad may not have run. Reentrant public loads may consume ready packages or
complete an independent component; a new component cannot refer back into one
already running PostLoad. Requests that reenter the notifying component fail with `CircularDependency`.
Callback exceptions produce a classified load failure, discard the incomplete
component and restore loader/report state. This cleanup does not compensate
notifications, compilation requests or other external effects already executed.

Internal references use export indices. Cross-package hard imports target an
exact top-level asset; cycles work because skeletons exist before values are
applied. Missing fields keep constructor defaults. Authored fields absent from
a known declaring type are discarded, including fields in nested structs and
containers. Discarding a tag suppresses assignment even when its import was scheduled.
A current property or explicit historical route is never treated as removed
when its type is incompatible. For admitted data, unknown classes or declaring types,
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
saves, unloads and mutation entry points reject the call. Ignoring a rejection
within that scope invalidates the batch. An unrelated thread cannot invalidate
the batch by attempting a live load. Callback exceptions return InvalidClosure (allocation
failures return BudgetExceeded) after candidate ownership unwinds.
Graph owners retain exact strong references to their objects and external dependencies
across GC. Active load components and projection fences return Busy; preparation
rechecks fences after disk validation and never clears a fence.

The private transaction records only exact package generations admitted by its
calls, including transitive dependencies. On failure the owning tool drops
candidate graphs, then calls `Unload`; InUse retains the records for retry.
A dirty or newly created tracked package defers the entire batch. Otherwise
the collector follows current object references, including candidate pins
and unsaved live edges. The saved dependency graph affects loading only.
A replacement at the same path is outside the transaction. Successful reload
publishes the new graph and leaves its dependencies to ordinary GC.
Destroying the transaction drops its weak records without forcing collection.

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
structured failures preserve the old graph. After commit the new graph is the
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

## Construct-Free Inspection And Mutation

`ValidateAssetPackageBytes` validates in-memory main and bulk bytes with their
mounted package identity. Disk inspection reads validated linker tables without
constructing exports, loading dependencies, invoking serializers or changing
dirty state. Unlike the bounded
Registry read, `ReadValidatedAssetPackageHeader` checks the mounted identity,
exports and required companion bytes before returning metadata. Storage tools
can request BulkData descriptors and shared external slices from that same read.
Inspection and explicit catalog admission use `ValidateOnly` so the linker
does not retain a second copy of the external payloads.

`ReadAssetPackageInventory` returns metadata, export identities and exact
references from one snapshot. Export IDs index the export list starting at
one. A reference binding error leaves export identities available for audits.
On binding failure, `ReferenceError` holds the cause and `References` is empty.
Check the diagnostic before treating the list as complete.

Mutation tools use Registry package edges to select candidates, then open only
those requiring exact inspection. `ReadAssetPackageReferences` reads the main
file and companion under shared read access, validates the mounted identity
and returns a snapshot with the main file fingerprint and ordered edges, even when empty.
The ordered results include hard imports, soft paths and redirect destinations.
Cook discovery and deletion also request internal export edges.
`ReadAssetPackageHardTargets` collects target asset paths, skipping soft
references and edges owned by excluded top-level assets. Nested sources
inherit their root export's ownership.
An unreadable package yields no target set and blocks deletion. Rewrites operate on detached
linkers, preserve untouched values, rebuild Registry metadata, validate the exact output closure,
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
The package recommends canonical resave without becoming Dirty.
Loading does not rewrite source bytes. The next explicit save emits only
the current schema. Construct-free inspection retains an informational
`UnknownField` finding for removed authored fields without marking the package
incompatible. It does not instantiate objects or discard bytes on disk.

The read-only `AssetMaintenance` compatibility probe freezes registered schema
identity, invokes Runtime's construct-free schema inspection, and reports
canonical identity/deprecated-route evidence with stable physical offsets and
fingerprints. It constructs no `DObject`, loads no dependency, invokes no
callback, and writes no authored file. The Editor compatibility window and
`DevTool asset check` consume the same deterministic records.

Canonical resave writes v19 through ordinary saving and accepts supported-format
inputs. Planning captures exact package identity, main/bulk fingerprint,
format, entry kind, residency, Dirty conflicts, compatibility, and evidence.
Apply revalidates the fingerprint, loads through the ordinary package reader when
required, waits for family-owned save-readiness recovery, and publishes through
`SavePackages`. Verification rereads the exact v19 closure and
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

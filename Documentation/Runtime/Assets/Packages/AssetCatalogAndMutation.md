# Asset Catalog And Mutation

Summary: Define mounted package discovery, rebuildable catalog/reference projections, synchronous asset mutations, and irreversible deletion.

Modules: Core, AssetRegistry, Engine, AssetTools, ContentBrowser, DurinEd, LevelEditor

Last reviewed: 2026-12-30

Package identity, serialization, loading, and residency are defined by
[Asset Packages](AssetPackages.md). Authored, derived, and cooked storage
classes are defined by [Asset Data Lifecycle and Storage](AssetDataLifecycle.md).
This document owns only rebuildable discovery/reference projections and
asset mutations over those package identities.

## Catalog Ownership

`FPackageData` describes one persistent package: its physical file, format,
dependencies, bulk segment, and complete `TopLevelAssets` list. Each list entry
is an `FAssetData` with an exact asset path, class, optional exact object
redirect destination, primary ID and named bundle metadata. Management data is
separate from reference edges; see [Primary Asset Management](PrimaryAssetManagement.md). Packages have no representative class, entry kind, or
redirect destination, including when they contain exactly one asset.
`FindPackageExact(FPackagePath)` returns `FPackageCatalogEntry`;
`FindAssetExact(FTopLevelAssetPath)` returns `FAssetCatalogEntry` containing the
exact asset and its owning package from the same revision. Package-wide policies
inspect all asset records; class-specific operations select an exact asset.

`FAssetData::IsMapAsset()` identifies World exports. `FPackageData::ContainsMap()`
reports whether the package contains a World. Cache schema 12 stores the saved hash, exported class names, custom versions and persistent
`PackageFlags` mask, including `ContainsMap` and `CookGenerated`. Both file
extensions share a catalog key. DAST v19 stores the mask in the fixed summary.
Bounded scans and full reads project the same flags even before project
classes register. The GameThread uses registered classes for per-export
World identification. The summary remains authoritative for package queries.

Merged queries keep package metadata from disk while live exports supply
asset tags. Loading a generated cell preserves its package flags.
Map selection requires a non-generated package and a registered World class.
Full load verifies the resolved export classes against the summary before construction.

Merged live/on-disk queries publish `OnAssetQueryChanged` events. Dirty edits and top-level export registration or removal coalesce by package path.
Synchronization compares each affected resident package with its previous exports.
An empty resident package still hides its saved exports from the merged query.
Loading or unloading a single package compares its live exports with its cached
disk records. A path present in both sources publishes a modification when its
source changes, even if its metadata matches. Unloading restores the disk rows.
Contiguous catalog publications update the affected package paths together. The
registry checks the final publication revision and copies the requested disk records
under one read lock. A missing path at that revision removes its cached disk record.
Resident exports keep precedence and receive modification events for changed package
metadata. Revision gaps or mismatches, renames, cross-package
replacements and mount changes trigger a full comparison. Catalog publications
provide committed deltas after unlocking on the publishing thread. Listeners defer owner-thread work. Deferred
work coalesces publication, and query reads synchronize before returning. Asset runtime shutdown closes asynchronous query publication and waits for its queued Game task before retiring packages. Reopening enables future submissions. Query reads continue to synchronize dirty metadata on demand.
Asset pickers enumerate the merged query on opening. While open, they update
candidates for the asset paths in each batch. A full refresh enumerates the
query again. Catalog revisions remain native publication/deletion consistency checks. Committed mount events
invalidate query metadata and coalesce a full-refresh notification; queries keep
no mount-version cursor.

For authored execution, mounted `Content` is authoritative. `AssetRegistry/Registry.bin` is a
rebuildable, deterministic discovery snapshot keyed by virtual mount and
normalized package path; it is never a content mount or a source of package
bytes. Startup enumerates every registered auto-scan mount once. A package in a
manual-scan mount remains a valid authored identity but becomes load-visible
only through explicit admission. Exact file-size and stable last-write-time
matches may reuse cached package facts plus the complete top-level asset list:
exact asset path, class, and optional exact redirect destination. New or changed
files read only the declared bounded front matter. V9 metadata is projected by
CoreDObject's construct-free Registry reader. Unsupported
versions fail before metadata publication; ordinary discovery has no legacy
header fallback.

Cooked execution publishes the catalog and references from the manifest-bound
registry index before reflected defaults are constructed. If index validation
fails, the previous revision remains visible. Each disk load checks package
identity against the admitted generation. Primary ID/bundle discovery reads this same catalog
and needs no Editor services or live-object scan. See
[Cooking](../Build/Cooking.md#primary-asset-policy-and-cooked-discovery) for
inclusion policy and current-format admission.

Schema, package-format, serialization, mount-manifest, or snapshot corruption
causes a nonfatal rebuild. Full validation bypasses fingerprint reuse but keeps
the same front-matter boundary; it does not read export/value payloads.
`AssetsSaved` publishes committed metadata and verified file stamps.
Engine validates asset identities and redirect destinations before commit.
Each package replaces its metadata, fingerprint and outgoing references
together. Listeners observe the updated Registry outside the write lock.
Empty batches and unchanged records produce no event.
Full scans and explicit deltas retain
validation and revision checks. External file admission uses an add-only delta.
Package removal uses `PublishAssetRegistryDelta` directly. Internal Engine
`RefreshSavedPackages` reads only the affected records at the expected
revision before resolving files and publishing the reconciliation delta.
Affected paths may be fenced while a failed projection is reconciled. Public callers receive
owned `FPackageCatalogEntry`/`FAssetCatalogEntry` values and immutable `FAssetCatalogSnapshot` values,
never pointers into mutable storage.

### Asset Discovery And Lifecycle

`CaptureAssetQuerySnapshot` and `FindAssetExact` discover assets from both live
memory and disk by default. `EAssetQuerySource::OnDisk` selects only persistent
metadata and remains safe for detached readers; `InMemory` selects live assets.
All/InMemory queries run on GameThread. A live package's current export set
supersedes its disk export set, including renamed or removed exports. Private
preparation graphs, templates, transient exports, PIE packages, garbage and live
packages outside registered mounts are excluded.

`FAssetQuerySnapshot::Assets` contains independently addressable `FAssetData`.
Its `Packages` contains genuine disk `FPackageData` only. `FAssetCatalogEntry`
succeeds when its asset exists; `Package` is absent for unsaved assets. Querying
never manufactures a zero-filled persistent package record. Existing
`FAssetCatalogSnapshot`, `FindPackageExact`, dependency closures and publication
admission continue to describe disk packages exclusively.

CoreDObject exposes live package enumeration and metadata-change events over its
existing registration. AssetRegistry caches value metadata with non-owning object
keys; it neither owns residency nor scans the entire object array. Registration,
graph application, rename/relocation, eligibility changes and garbage marking
invalidate metadata. Metadata-neutral authored edits do not publish asset changes.

Creation, modification, rename and removal events carry exact asset identities and
intended package filenames. Saving updates presentation metadata without duplicating
assets; unloading a saved asset restores disk metadata, while discarding an unsaved
asset removes it. Old snapshots remain owned values. The separate native disk catalog
revision/journal protects save, Cook and mutation admission from storage changes.

The process-local catalog revision advances only when published metadata
changes. `RefreshAssetRegistry` returns requested mode, completeness,
prior/resulting revisions, counters, warnings, and errors in one value. Explicit
Content Browser refresh reconciles every registered auto-scan mount; its folder
scope affects only presentation.

`FAssetCatalogSnapshot::ResolvePackagePath` and `ResolveAssetObjectPath` use only
the owned catalog and `FAssetPathQueryOptions`. Unloaded serialized class names
are valid metadata. Exact resolution preserves descendant suffixes across aliases;
redirect depth, cycles, missing targets, and corrupt redirect metadata remain
structural results. Later fences or publications cannot change an old query.

The free Registry resolvers inspect current metadata and fence every traversed
package, without consulting loaded types. Runtime operations use Engine's
`Asset/RegistryOperations.h` and its `ResolvePackagePathForOperation` or
`ResolveAssetObjectPathForOperation` to add loaded-class compatibility checks.
`ValidateResolvedAssetForOperation` validates captured aliases and the final
package before checking types. `ValidateAssetRegistryParticipants` compares
participant metadata and fences under the Registry mutex; unrelated publications
are admitted. This is a point-in-time check, not a lease on files or objects.
The revision is a publication concurrency token, never a fence or content identity.

Public headers remain split by responsibility: `AssetRegistry/Catalog.h` owns
discovery values and immutable queries, `AssetRegistry/References.h` owns the
reference projection, `AssetRegistry/Scan.h` owns reconciliation and cache
lifecycle, `Asset/Load.h` owns runtime resolution and residency,
`Asset/Mutation.h` aggregates Engine package persistence mechanisms. `Asset/PackageEditing.h` exposes bounded package-byte
transformations used by authoring tools and Cook. `IAssetTools` owns synchronous rename and referencer fix-up;
`ObjectTools.h` and `AssetDeleteModel.h` own editor deletion.
Runtime and offline consumers include these capability headers directly; the
former ambiguous root `AssetTools.h` aggregate no longer exists. The supported
aggregate entry points are defined by
[Asset Packages](AssetPackages.md#public-capability-boundary). There is no
public mutable catalog manager.

AssetRegistry and Engine asset APIs live directly in the `Durin` namespace.
Their domain is expressed by names such as `ReadAssetPackageInventory`, `FindAssetExact`,
`RefreshAssetRegistry`, `LoadObject`, and `SavePackage`; there is no redundant
public `Durin::Asset` namespace. File-private and cross-file implementation
details use `Durin::AssetPrivate` when they require a shared internal scope.

## Result And Diagnostic Boundary

Typed domain errors are the authoritative values used by program logic.

AssetRegistry exports `EAssetRegistryError` and `FAssetRegistryResult` for
discovery, bounded header projection, snapshot, and publication failures. Results
contain `FAssetRegistryErrorContext` rather than prose: precise reason, owned path,
actual/expected bounds or revisions, filesystem code and complete
package Reader cause. `FormatAssetRegistryError` is the presentation boundary.
Nonfatal cache-warning contracts remain separate.
Engine status-only reads return `std::expected<void, UnifiedError::FError>`;
`SavePackageDetailed` returns `FSavePackageResult` by value. Asynchronous saves deliver the same type.
Read diagnostics retain domain/code identity, optional text and ordered context.
Request cancellation belongs to the request. The Registry owns path fences.
`FSavePackageResult::Error` is the sole optional failure channel. Read, encoding
and Registry failures retain their original identities; they are not remapped
through a write-error enumeration. Asset-write policy rejections use the
`AssetWrite` domain. Only native write reports carry observed write effects. Redirector fix-up,
deletion validation and companion-ownership queries return an optional error.
An empty result indicates success. A failed ownership
query cannot establish that a file is unclaimed. The mutation owner tracks
attempted and published effects.
Browser capability and execution queries return their operation-specific bools;
there is no public Valid/Stale/Rejected deletion protocol. File staging tracks
participant paths and backup roots. The package writer records physical save
details in the shared result.
AssetRegistry owns its native result and its `ToError` conversion. Ordinary save notifications do not change the writer outcome. Errors format through `ToString` only at presentation boundaries.
Cook inputs and contributor callbacks use their Cook-owned result types.

## Reference Projection

Full publication accepts an expected revision and the package catalog.
AssetRegistry checks package identities and metadata, including dependency
ordering and redirect destinations. It derives hard, soft and redirect edges
from each package with the same rule for full publication and incremental
updates. Duplicate `(source, target, category)` edges collapse. The catalog
and derived edges become visible together. Full publication validates and
builds the owned candidate index outside the write lock, checks the expected
revision again under the lock and swaps both containers. Old storage is
released after unlocking. Package metadata supplies file
size, timestamp and format version when needed.

Mounted scans admit at most 1,000,000 distinct package edges. A failed scan
retains the previous revision. Callers that require fresh discovery check
`FAssetCatalogRefreshResult` for that attempt. Reference queries describe
only their published revision and carry no scan diagnostics.

Package metadata owns outgoing dependencies. AssetRegistry maintains
incoming edges by target, ordered by source and kind. Removing a package
removes its outgoing edges. Other packages may still refer to the missing
target. `GetAssetReferencers` copies one target's edges.
`GetPackageReferenceCounts` reads outgoing counts and incoming categories
at one revision for a registered package. `GetAssetReferencerPaths` returns
unique sources in index order, including references to absent targets.
Neither query materializes package records or an intermediate edge list.

`CaptureAssetReferencers` owns incoming buckets at one revision. Callers
choose how much package metadata to copy with `EAssetReferencerRecords`.

| Records | Use |
| --- | --- |
| `None` | Edges only, including redirector grouping and cache parity checks |
| `Targets` | Records of covered targets for redirector retirement |
| `TargetsAndNonSoftSources` | Selected targets and sources of hard or redirect edges for deletion analysis |
| `TargetsAndSources` | Source metadata for rename and reference repair |

A covered target with no incoming edges has an empty bucket. Upstream
traversal follows redirect edges only and includes visited aliases as targets.
`RevalidateAssetReferencers` compares retained records and covered edges
against the live index under one read lock without copying them again.
When target records were requested, an absent target becoming registered
invalidates the query. Fences on targets or retained records also invalidate
it independently of revision changes. Only successful checks advance the
query revision.
`TryCaptureAssetPackagesAtRevision` rejects a changed revision and omits
absent packages from a successful result.

Cook discovery and primary Cook rules use a stable catalog for path
resolution and forward dependencies. Content Browser menus read unique
source paths for the selected package. Rename captures old and destination paths
together before changing identities. After a revision change it compares
the corresponding records and incoming buckets, including absent targets.
Fix-up rechecks forward chains and final destinations after loading sources.
It groups aliases through
shared owners and upstream redirects. It queries again after saves and
callbacks that change the revision, then checks current redirect resolution
and incoming edges before retiring a whole alias package.

There is one rebuildable cache, `AssetRegistry/Registry.bin`. It contains the
complete persistent package metadata projection and never contains object ids,
declaring fields, container routes, display paths, or canonical Map-key tokens.
There is no second cache or payload-extraction pass. Incremental scans reuse
an exact identity/size/stable-timestamp match; full validation reparses bounded
front matter. Both produce identical package metadata and edges.

An exact object/property occurrence is transient Engine tooling data. Rename
and redirector fix-up select candidates using package edges, then query
[exact references](AssetPackages.md#construct-free-inspection-and-mutation).
Use `FindReferencers` with `EAssetReferenceKind::Redirect` for reverse
redirect lookup. A package edge is sufficient for a single target export.
For mixed packages, read current occurrences to disambiguate the selected
asset. No occurrence cache survives the query. After saving, check the
published index and re-read ambiguous edges. Loaded fields are also checked
because unsaved edits may have no disk edge.

The Cook coordinator combines project settings, explicit roots and manager
policy in one discovery pass. It follows canonical hard
and soft edges, checks final classes and handles cycles. Redirects can lead to
a retained package without retaining the alias. Runtime loading and unload guards continue to use
package-header hard dependencies. Cook discovers aliases and final participants
from a stable source tree in a dedicated process. Unrelated Registry revisions
do not invalidate reuse. Build-only inputs do not extend runtime reachability.
See [Cook and publication rules](../Build/Cooking.md)
for the standalone host, ordinary loading, and dependency responsibilities.

## Duplication

Editor creation and duplication, explicit targets, unique naming and Dirty-copy
retention are specified by [Editor Asset Tools](../../../Editor/Architecture/Assets/AssetTools.md#creation-and-duplication).
CoreDObject supplies the graph-copy primitive; Engine exposes no parallel asset
creation or duplication command.

## Editor Orchestration Boundary

AssetRegistry owns persistent package discovery, bounded header projection,
immutable package metadata and dependency snapshots, their revisions, and the
single rebuildable registry cache. CoreDObject owns object/package construction
and graph copying, reflected capture and package persistence. Engine owns asset
publication transactions, package residency, exact
on-demand package inspection, Cook, bounded package-byte transformations, and
catalog reconciliation. AssetTools owns object rename and fix-up preparation, validation,
save ordering and alias recovery copies. `Asset/PackageRemoval.h` supplies bounded
batch residency release and catalog removal against expected package metadata
and revision. Both calls borrow the record map for the synchronous operation.
Only explicitly selected paths participate in removal. The map may also
contain outside referencers. Duplicate paths and absent or mismatched
records fail admission before any resident graph is retired. It owns no selection, warning, companion-ownership, or physical
deletion policy. `IAssetTools` owns asset creation, duplication, import, rename and referencer
fix-up. `ObjectTools` and `FAssetDeleteModel` own deletion policy, analysis and
confirmation over a private native executor. Editor hosts own UI and presentation;
AssetTools additionally owns recursive ordinary-file planning and permanent
physical deletion for mixed selections; ContentBrowser adapts provider selection
and publishes committed effects through that private core. Data sources notify browser views of committed changes. Authored filesystem
operations remain outside global object-edit Undo/Redo history.

Catalog scans and cache reloads retain canonical serialized plugin references
when the plugin mount is inactive. The catalog indexes their identities for
reference queries. Asset loading still requires active mounts for serialized
plugin dependencies, and Cook validates the selected dependency closure.

## Editor Operation Results

Creation and duplication return live Dirty objects or nullptr. File-list imports
return successful objects only; managed tasks retain zero or more actual outputs
through completion, including outputs whose optional save failed.
Editor package saving and prompt results belong to the
[save facades](../../../Editor/Architecture/Assets/AssetTools.md#saving-and-feedback),
not IAssetTools. Single-package saves report physical commits and Registry
publication independently. Creation and
copying use scoped feedback rather than trailing diagnostic parameters.
Rename returns bool and referencer fix-up returns void, with scoped feedback and
exact identity events as defined by [Editor Asset Tools](../../../Editor/Architecture/Assets/AssetTools.md#rename-and-referencer-fix-up).
Deletion returns object/folder counts through ObjectTools and exposes incremental
analysis through FAssetDeleteModel; see the [deletion contract](../../../Editor/Architecture/Assets/AssetTools.md#deletion).
No common editor result envelope is introduced.

Native `FSavePackageResult` retains disk effects and recovery paths at the owning I/O boundary. Package deletion fences
affected entries before reporting a partial failure. A failed operation may
have already changed files. Callers that need evidence of partial commits
observe the owning native persistence boundary. Browser commands return booleans and
operation-specific item outputs. Their independent item-update notifier drives refresh from observed content changes;
the Panel does not receive native write effects or an operation-result envelope.
Folder validation returns bool with an optional diagnostic; automatic naming
checks only the existing-name identity before trying another candidate.
The level-document move coordinator forwards bool and display text from editor
feedback without rebuilding a structured write error from that text.

Batch progress and observed write effects remain in the owning completion report.
Diagnostic errors do not duplicate saved-package counts, the failing package or
write-effect state; presentation combines the error with those completion facts.

## Asynchronous Save Staging

Use `SavePackage` for synchronous success or failure, `SavePackageDetailed`
for the full write result and `SavePackageAsync` for a task carrying that
result. All accept `FAssetPackageSaveArgs`. Engine checks package readiness,
mount access and Registry metadata. CoreDObject owns file persistence, disk
export tracking, Dirty state and the saved event. See
[Package persistence](../../ObjectSystem/PackagePersistence.md#operation-lifetime-and-completion)
for snapshot lifetime, waits and shutdown.

Registry publication uses the encoded revision and committed file stamp
after file access is released. Package notifications follow publication.
A listener can read the new content or synchronously save a different
package. Saving the same package recursively is rejected. Listener exceptions
and backup cleanup warnings leave the save result unchanged. See
[writer outcomes](../../ObjectSystem/PackagePersistence.md#writer-outcome-reports).

Scene import registers each validated package once its dependencies are usable and marks them Dirty before optional persistence. It submits ordinary protected tasks
for asynchronous saves, or ordinary synchronous saves. Cancellation stops submission before the next package. The current save finishes.
Cancellation or save failure leaves imported objects resident; the import report carries the independent
`FAssetBatchSaveResult`. Registration has no persistence callback.

Ordinary saves serialize hard and soft references during capture. Commit checks that
the captured package is still live at its original identity and that the
destination still maps to the same writable mount path.
Changes to catalog records alone do not invalidate captured
bytes. `FAssetSaveBatch` records one path and native result per input in
`FAssetBatchSaveResult::Outcomes`. Independent members can commit out of order.
Use each member's physical write state even when its result carries an error.

Engine chooses the input order, prepares each member and decides whether
to cancel or retry. CoreDObject owns pending and running requests. A retry
of a known uncommitted failure gets a fresh capture before untouched members,
after any already captured revision waiting for capacity. Cancellation
discards pending captures and drains accepted writes. Tick uses a soft
frame budget and Finish can complete without a host tick.

Editor features observe the save result once at their own completion boundary.
Closing the UI releases its callbacks while accepted work continues.

Ordinary saves update the affected package records and outgoing references
together. Prepared package admission uses the current catalog revision for
the checked addition.

Synchronous AssetTools `LoadedDirtyPackage` batches save each distinct package
independently and continue after failures. `AffectedAssets` contains committed
packages; path-associated `Warnings` report save errors.
A mixed batch returns a failed terminal state with `PartiallyPersisted`, retains
the successful files, and emits one completion notification for those successes.
Content Browser refreshes after partial persistence even when the aggregate result
is unsuccessful. Canonical resaves retain per-package
verification and recovery. Before writing, the selected path must match the
mounted save destination. Failed verification restores that file, its write
time and the prior presence and bytes of its bulk sibling. A checked
`RefreshSavedPackages` delta reconstructs the disk record and incoming
index from the restored header. Failed restoration or reconciliation fences
only this package. Earlier packages and independent callback writes survive.

## Rename And Private Byte Transformations

Editor rename/move is object based and owned by
[Editor Asset Tools](../../../Editor/Architecture/Assets/AssetTools.md#rename-and-referencer-fix-up).
Normal rename changes the selected object and its package identity together;
explicit paths support independent object names. A multi-asset package keeps
unselected exports. Hard references retain their live pointers, matching soft
paths preserve subobject suffixes, and writable referencers may be rewritten as
part of rename. Dirty authored values do not require a preliminary save.
Engine's committed live identity publisher emits Registry OnAssetRenamed once,
with the new exact asset record and old soft object path. Disk publication and
projection reconciliation do not repeat this identity notification.

Cook remaps redirected references in `CanonicalizeCookLinker` while preserving
the identity of the package being saved. Editor Fix Up
uses ordinary saves. Before retiring a pure alias package, AssetTools checks
the current header against the catalog and compares resident source bytes.
It rechecks file identity and writable mount safety after release callbacks.
Loaded material functions notify callers through their existing compile policy
after identity publication; manual callers retain their accepted generation.

Owned authored payload closure is metadata-derived. DAST companions follow the
validated BulkData descriptors and writer closure; temporary and backup files are not
authored payloads. See [bulk publication ownership](../../ObjectSystem/BulkData.md#publication-and-companion-ownership).

Editor Fix Up retains verified preimages of alias files under
`.durin-asset-mutation` on settings or removal failure. A committed package
save survives later failures. Registry publication failures fence the affected
paths. Retry from current content after reconciling fenced paths. There is
no cross-file atomic commit or startup replay.

Fix-up reports failures and recovery backup locations through editor feedback.
AssetTools checks the original Project.yaml bytes before writing affected
keys together and verifies the result before alias deletion. Later failures preserve valid aliases and
previous committed work for a subsequent repair or manual recovery.

## Deletion And Fix-Up

ObjectTools and FAssetDeleteModel own editor deletion analysis and confirmation.
The model owns one scoped query across object scanning, package analysis
and confirmation. Deletion entries store package paths and checked companion
files. The query owns the expected metadata throughout execution. Companion
candidate scans exclude the selected packages before copying records.
Each pass rebuilds live ownership and exact disk reference
checks using the validated query. After an earlier removal or save advances
the revision, partial deletion queries only the package being inspected.
Before retiring its exports, verify the live package, original registration
or absence, expected metadata, current references, ownership and file hashes.
Only a selection that began unregistered can remain an in-memory edit.
A vanished registration stops the remaining work before mutation.
The query retains every edge, but copies package records only for selected
targets and sources of hard or redirect edges. For each target, count one
soft reference per source outside the deletion set. A source that
also has a hard or redirect edge to any selected target still needs exact
inspection.

On revision drift, compare the complete incoming buckets and retained
records at one fresh revision. Changing only a soft-only source's metadata
leaves the warning valid. Adding, removing or redirecting an edge invalidates
confirmation, even if the warning count is unchanged. A fenced soft-only
source still blocks admission. Whole-package, partial-export and mixed
selections accept unrelated publications before release. Recheck absent
targets, originally empty incoming buckets and possible outside companion
owners at the same accepted revision. Recheck live owners and disk identity
before removal. A conflicting publication during those checks stops the
attempt if the revision can no longer be verified.
Release and publication independently check the accepted revision, package
metadata and external hard or redirect sources directly under a registry read
lock. Neither operation copies incoming buckets. The lock is released before
file I/O, object retirement and callbacks. After release, revalidate the
captured participants, ownership, project warnings and package absence from
residency. Unrelated publication can advance the accepted revision used for
removal. Conflicts retain files without replaying retirement callbacks.
Only selections with companions need an outside ownership query.
Confirmation warnings count distinct soft-referencing
packages and distinct project keys per package. Partial selection
matches exact exports and the unique world of a map package. Confirmation text
and feedback identify the keys that would dangle. These warnings allow the
user to continue. Deletion rechecks the active project and the affected
setting keys and target identities before release. Each remaining partial
package rechecks its own warnings before mutation. A project switch, failed
settings read or changed warning invalidates the affected operation. Unrelated
edits to valid settings, comments and formatting do not invalidate confirmation.
Deletion never writes the settings file.

An authored main file and its derived `.dbulk` have one owner. Registry
`CaptureCompanionCandidates` matches exact normalized physical files using
[Core comparison keys](../../Core/FileIO.md#physical-path-contract) on
absolute lexical paths. A private index maps each derived bulk path to
all registered package paths that could claim it, including records with
zero cached extent. Full publication swaps the index with the catalog.
Deltas maintain changed bindings. Exact queries
exclude selected owners and return each outside package once for inspection
after unlocking. Folder subtree queries remain separate.

At analysis and again before release, whole packages and partial saves
must have distinct companion keys before their owners can be excluded
from the outside query at the accepted revision. Inspection, hashing and
deletion use the original filenames.

For outside records and individual folder entries, inspect current bounded
headers and physical bulk extents even when cached bulk extent is zero.
A missing main file has no claim. An unreadable potential owner or multiple
claims block destruction. Unrelated files and unrelated owner metadata do
not participate. Asset saves that write or remove bulk reject another
registered package with an existing or indeterminate main file at that stem
before committing the writer-held destination.

Project references use the existing [project settings](../../../Workspace/WorkspaceProjects.md#project-game-settings)
parser. Rename and Fix Up validate the final primary data export, unique world
and editor mount before updating the active project. A failed reload retains
the alias so a retry can use the current disk contents.

Deletion never rewrites persistent paths. ObjectTools and the native asset delete
model own exact selected exports, reference analysis and confirmation. The model
allows selected Dirty loss, preserves unselected siblings and permits an unused
redirector to be selected alone. Disk analysis includes internal export edges
and compares hard targets by top-level asset path. It follows each source's
outer chain to exclude jointly selected owners. Soft paths do not block
deletion. Each scan reuses a candidate package's hard target set across
selected objects. Commit and partial-package checks each start a fresh pass.
A failed package read or reference binding keeps the candidate
package in the blocking set. Incoming aliases, external persistent/live
references, loading state, open levels and rooted/native owners retain their
normal protection. See [Editor Asset Tools](../../../Editor/Architecture/Assets/AssetTools.md#deletion)
for the editor-facing model and prompt contract.

AssetTools' private native attempt retains the catalog revision, exact
companion closure, project identity and affected warning pairs. Whole-package
file hashes live from pre-release validation through removal. Partial packages
keep their confirmed bytes as hashes from scan through their own mutation.
Both paths recheck permissions and file contents before acting.
File owns its private immutable ordinary-file/mixed-folder scope and physical
effect records. Execution checks current files and policy without rebuilding an
accepted scope. A stale pre-effect rejection may prepare a replacement that needs
fresh confirmation; a destructive attempt is retired before feedback. No recovery
copy, undo record, restore command or reverse callback is retained.

`ValidatePackageRemovalReferences` observes current references without collecting
or modifying graphs. The exact model-owned strong registrations are excluded;
other strong/function owners and external live referencers remain blockers.
`ReleasePackagesForRemoval` repeats native admission after file validation and
checks the complete batch before retiring any resident graph. Selected Dirty
loss is an explicit editor option; the default native primitive rejects Dirty
packages. Garbage package registrations retire before deferred collection, and
`PublishPackageRemoval` removes matching catalog entries only after their files
are absent. Partial persistence failures fence affected Registry projections.

Open workspace documents retain native strong references even in inactive tabs
and read-only inspectors. Closing a document releases its own registration;
other consumers may continue to retain the same object. No type whitelist or
asset-wide reference exemption bypasses this protection.

AssetTools hashes each distinct package and companion file before releasing
resident packages. It rechecks live objects, project settings and the
catalog revision after hashing. Immediately before removing each file, the
delete model checks its path and compares a fresh hash with the recorded one.
Cached hashes and matching size/timestamps do not replace fresh byte
validation. A successful removal and a file observed missing at the final
check both count as evidence of a partial deletion. An inspection error
cannot establish that a file is absent. Each prepared deletion can enter
the destructive phase only once.

Rename and explicit Fix Up share a serialization pass over the union of indexed
referencers and dirty owners. The editor updates reflected and native soft
paths in place. Fix Up also resolves chains and repairs live hard aliases.
Save each affected package through the editor, even when the only change is
a hard import resolved by loading. An exact top-level tag requested by a
native serializer can be consumed without a reflected property. Unrequested
removed tags are still skipped and counted. Disk inspection alone does not
execute custom serializers.

Check publication and remaining incoming references before retiring aliases.
Unwritable or stale referencers block deletion. Failed saves leave valid
redirectors for a subsequent repair from current content.


## Related Documentation

- [Asset Packages](AssetPackages.md)
- [Asset Data Lifecycle and Storage](AssetDataLifecycle.md)
- [Content Browser](../../../Editor/Architecture/Assets/ContentBrowser.md)
- [Content Version Control](../../../Development/VersionControl/ContentVersionControl.md)

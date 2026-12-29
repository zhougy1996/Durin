# Package Persistence

Summary: Define Engine-free reflected package capture, synchronous and asynchronous persistence, and staged file commit ownership.

Modules: Core, CoreDObject

Last reviewed: 2026-12-29

## Ownership and Entry Points

Authored replacement intent is independent of save emission mode and of
non-mutating save overrides. Its sole state/facade and validated restoration
contract are defined in [Authored Property Overrides](PropertyOverrides.md).
CoreDObject decodes the package tables and owns the shared event graph.
Engine's [object loader](../Assets/Packages/ObjectLoading.md) interprets
asset fields and binds live references. Detached reads require neither
the asset registry nor a running loader.

`DPackage::Save(FPackageSaveOptions)` and
`DPackage::SaveAsync(FPackageSaveOptions)` persist
ordinary reflected package files without Engine or an initialized asset registry.
They do not admit assets, prepare texture payloads, validate catalog dependencies,
or publish asset metadata. Asset callers continue through the
[Engine save orchestration](../Assets/Packages/AssetCatalogAndMutation.md#asynchronous-save-staging).
CoreDObject depends only on lower layers for these operations.

`FPackageSaveOptions::Destination` supplies an explicit physical main file path.
The save operation checks the destination against the captured exports and
the sibling extension. `DPackage::ContainsMap()` derives the live
`EPackageFlags::ContainsMap` fact from current top-level exports through
`IsMapAsset()`. Removing the last World clears that fact. Loading restores
`CookGenerated` from disk independently of the current export list. Only
these two flags are eligible for persistence. See
[package paths](../Assets/Packages/AssetPackages.md#paths-and-mounts)
for extension selection and transactional replacement.
An empty destination invokes the optional `SetPackageDestinationResolver` callback;
without either, admission fails with `InvalidPath`. The resolver is configured and
called on GameThread and resolves once per operation. Logical package identity
still follows the Core mount/path contract; explicit physical destinations do not
require the asset runtime. Private prepared graphs are owned by Engine publication
and are not admitted by these ordinary save members.

`FPackageSaveOptions::Writer` selects an output backend. An empty selection
uses the file writer. Both entry points keep the writer alive through the
operation. CoreDObject owns completion, including failure recovery and Dirty
state. Engine supplies an optional `IPackageSavePolicy` for metadata validation,
destination checks and publication. A verified `FCommittedPackage` carries
the stamp and metadata for the encoded revision even on backup cleanup
failure. Metadata must match the encoded asset order, export indices and
dependencies.

`CapturePackage(Package, OutLinker, Mode, Policy)` produces detached linker
tables only on success. It requires no writer, destination or scheduler.
Cook can transform those tables before encoding. See
[package serialization](Serialization.md#package-harvest-and-export-writing)
for Delta, Complete and capture validation. A failed capture returns an
owning `FPackageCaptureError`. Its conversion to a `PackageCapture` error
preserves the underlying cause, object and field identities, archive code,
path and numeric bounds where applicable.

`FObjectSaveOverrides` indexes non-mutating edits by object and reflected
property. An object entry without edits omits the whole subtree. A property
entry without a snapshot omits that property. Override mutations return `std::expected<void, FSaveOverrideError>`
with owned object/property identities, exact layout/type mismatch facts, and
typed property-value or snapshot causes. Failed replacement preparation publishes
no new object entry or property override. `ToString` owns prose.

PreSave skips excluded subtrees in capture order. Selection after PreSave
inherits the retained parent's eligibility, so a newly transient parent
also hides its descendants. Transient references serialize as null. A hard reference to
an explicitly omitted local export fails capture before linker publication.

`FPackageCaptureOptions` supplies generic
archive targets, property filters and per-export redirect metadata. Engine adapts
its cook enums and concrete redirector objects at this boundary. Bulk capture
consumes immutable archive buffers and generic descriptors; family compilation,
source-data preparation and asset dependency policy remain in Engine.

Object identities, reference ordering, format version, bulk placement and
hashing are unchanged. `ObjectPackage::ReadPackage` provides detached read-back;
this API does not add a general object loader.

## Property type identity

CoreDObject interns immutable property types. Each `FPropertyTypeName` is a
four-byte process-local handle. Zero denotes an empty handle. Capture maps
archive descriptors directly to tag types, preserving declared enum signedness,
native Struct versions and the reflected Bool correction. Struct types identify
their owner without repeating the members. The pool owns exact UTF-8 qualifiers,
scalar metadata and ordered child handles. Published entries stay stable.

The [v19 tagged codec](../Assets/Packages/AssetPackages.md#tagged-package-codec)
writes descriptions inline, with no process-local indices. Both export and
Struct fields use `FPropertyTag`. Each tag carries its own type, so the reader
can decode sparse fields directly without a separate schema table.

The logical Archive keeps weak and owning references distinct. Both use the
same typed object index in v19. The package schema maps either wrapper to
that representation recursively, including Array elements and Map values.
The live descriptor selects the wrapper during deserialization. A type-default
Struct must serialize both kinds explicitly to preserve the saved indices.

Capture includes strong imports. Cook also harvests weak
references, as does a cross-package link between exports with the same
logical outermost object. `FPackageCaptureOptions::ExternalPackageRoots`
provides save-scoped bindings from external top-level exports to that object.
Only live keys identify a shared root. Ordinary weak references resolve
against the completed import table during materialization, independent of
field order. Missing entries produce a null index. See the
[asset reference model](../Assets/Packages/AssetPackages.md#reference-model).

### Detached container storage

`DObject/PackageContainer.h` defines `FContainerLayout`. The interned type
selects one storage form for every Array, FixedArray or Map. A row is one
element or one key followed by its value. When every part is Bool, Byte,
a fixed-width integer, a float or an Enum, `FSerializedValue::Bytes` stores
contiguous rows in little-endian order without padding or a count prefix.
Enums use their declared underlying width. Bool accepts only zero and one.
All other containers use `Elements`, with adjacent key and value nodes for
Maps. Nested containers choose independently. A node may never carry both.

Count and stride determine the required extent. Packed values obey the same
field and depth limits as individually visited elements. Delta preserves
bitwise numeric identity, including signed zero and NaN payload differences.
Property diagnostics identify the first differing index.

The DAST v19 codec still emits typed values with variable-length integers,
canonical floating-point bits and canonical Map order. The packed memory
layout is local to the detached linker.

## Operation Lifetime and Completion

`DPackage::SaveAsync(Options)` returns
`Tasks::TTask<FSavePackageResult>` for Engine-independent file persistence.
Engine's `SavePackageAsync(Package, Args)` returns
`Tasks::TTask<FSavePackageResult>` with asset policy and Registry publication.
There is no implicit file-only fallback. Options are
copied at submission and must own their state or keep borrowed state alive until
the task and async-save owner retire. Every ordinary rejection returns a valid,
completed task containing the original error; no admission output or invalid-task
failure channel exists. A successful task execution can contain a failed save
result. Accepted admission alone is not successful persistence.

Before serialization, capture invokes `DObject::PreSave` once per selected
object with authored/cooked target context. Typed failure aborts capture, and
persistent graph growth is rejected. Hooks must preserve authoring semantics.
Authored capture also invokes `OnCookEvent(PlatformCookDependencies)` with
`bCooking == false`. Valid package declarations populate the separate
`FPackageMetadata::BuildPackageDependencies` list; non-package Cook values are
ignored during authored saving. These edges create no runtime imports or hard/soft
references. The Registry persists them beside primary/bundle metadata; earlier
registry versions have no reader. Engine Cook reevaluates current object declarations rather
than treating saved metadata as complete cache evidence.

Generic cooked selection applies object/ancestor eligibility even without an
Engine-supplied filter. Valid policy-stripped hard targets serialize null without
changing the live pointer. An arbitrary caller filter or explicit save omission
is not proof of target-policy stripping and retains its existing failure contract.
Byte-producing capture still requires exports; the Engine Cook entrypoint reports
omitted packages before invoking it. See [Cooking](../Assets/Build/Cooking.md).

Capture and live-object access run on GameThread. An accepted save owns its
snapshot and keeps the required objects alive through completion. Dropping the
task handle does not cancel it. A final result includes file errors and, for
asset saves, reflects completion of Registry publication on GameThread.

For authored saves, CoreDObject clears Dirty when protecting a captured snapshot unless
`bKeepDirty` is set. An uncommitted failure restores a previously dirty
package. Edits made during staging stay dirty. Only a committed save records
disk exports and broadcasts the saved event. Object filters, property filters, Cook and nonempty
save overrides preserve the original disk membership, digest and Dirty state.
These snapshots do not emit the saved event.

If a saved listener throws a standard exception, the revision remains
committed. Cleanup and asset publication continue. The result reports
`PackageSaveErrors::PublicationFailed` unless cleanup also failed. In that
case it retains the cleanup error and recovery paths with the listener
diagnostic attached.

Async saves require a running scheduler and an accepting GameThread executor.
File and asset saves share bounded capacity for pending operations and their
detached output. This budget does not bound peak capture memory. A snapshot
that cannot fit returns `PackageSaveErrors::TooLarge`. Temporary pressure or a
duplicate pending save returns `PackageSaveErrors::Busy` to a single submitter.
`FPackageSaveQueue` owns admission and progress for a batch. A temporary
deferral preserves any captured revision and does not repeat PreSave. A
blocking batch makes progress without host ticks or unrelated callbacks.
Abandoning a deferred save restores previously dirty state. Accepted saves
finish even if the submitting queue is destroyed.

Hosts use `DPackage::OpenAsyncSaves` with positive operation and byte limits.
`PollAsyncSaves` reclaims completed entries. `CloseAsyncSaves` rejects new
async submissions and leaves accepted work available to drain.

`DPackage::HasAsyncFileWrites()` reports disk work only, including protected
staging. `WaitForAsyncFileWrites()` snapshots admitted disk tasks and waits that
cutoff. It returns after those tasks retire and returns immediately for an empty cutoff.
A write callback must not wait for its own write. Publication and later submissions are outside this wait.
Domain I/O errors remain in typed save results,
independently of the worker task state. GameThread can wait directly on a final
save task and execute its publication once the disk prerequisite retires.

Headless hosts initialize the Game named-thread executor and call
`DPackage::DrainAsyncSaves(OutError)` on GameThread to finish admitted work
through publication without pumping unrelated callbacks. A successful drain
says nothing about individual save results. Inspect each task for errors and
recovery paths. A targeted wait may publish on the calling stack. Defer drain
until after queue callbacks return. Recursive drain and async submission
during publication or drain return Busy.

Engine and asset-runtime shutdown close admission and drain accepted saves.
Standalone hosts must do the same before releasing resources or stopping the
scheduler. Synchronous saving requires no task scheduler.

## Commit and Recovery Boundaries

The main file and its external bulk companion form one replacement set.
An obsolete companion is removed as part of the same save. A failed
replacement must preserve the previous set or report what needs recovery.

Before serialization, record destination stamps for the main file, companion
and alternate package extension. Retire a previous extension only when its
contents match the package's last disk image. Recheck for conflicts at commit.

Each `FPackageWriteFile` supplies the destination, expected stamp and optional
contents. Absent contents request removal. An empty buffer writes a zero-byte
file. The file backend owns staging and backup paths. It must leave unrelated
files untouched and clean up only its own output. Finish staging before
committing or destroying the operation.
A protected commit remains reversible until finalization. Finalization
releases backups and rollback restores previous files. Abandoning an
unfinished operation cleans up owned stages and attempts rollback.

The file writer rejects missing or changed stages and conflicting destinations
using existence, size and modification time. These checks cannot guarantee
detection of changes that preserve those facts or race publication. Coordinate
cross-process writers externally. In-process rollback provides no multi-file
crash recovery. Engine reports repair paths and fences stale catalog entries.

### Writer Outcome Reports

Read `FSavePackageResult::State` independently of `Error`. A successful phase
does not imply a committed save. Preserve the original typed error and its
context, including native causes or field routes, together with any
`AffectedFiles` and `RecoveryFiles`.

| Producer / outcome | State and payload | Interpretation |
| --- | --- | --- |
| Protected commit succeeds | `Committed` | Backups remain until finalization or rollback. |
| Protected commit fails and restoration succeeds | `NotCommitted`, original error | Previous destination content was restored. |
| Rollback cannot restore a member | `RecoveryRequired`, error and retained `RecoveryFiles` | Manual recovery may be necessary; failure does not imply unchanged files. |
| Finalize fails to release a backup | `Committed`, error and retained `RecoveryFiles` | Content was committed even though cleanup failed. |

## Physical File Admission

`FPackageFileAccess` atomically admits a set of physical paths for shared reading
or exclusive writing. Tokens can cross threads and release without thread-affine
mutex ownership. Keys use absolute, weakly canonical paths and Windows case
normalization; hard-linked files are rejected because their aliases cannot safely
be represented by independent path keys. Package writers acquire before
commit and retain ownership through finalization or rollback; staging remains
optimistic. Conflicts reject without blocking or retaining a partial reservation.
This is process-local cooperation, not an OS lock. Engine load, inspection,
resource registration and loose-resource reads participate in shared admission;
`TryReadPackage` reserves the main and companion together. Explicit bundles reserve
their complete destination set before publishing any member.

## Validation

`PackagePersistenceTests` checks saved bytes, dirty state, notifications,
capacity pressure, conflicts and recovery without Engine. `AssetPackageTests` checks Registry publication,
batch progress and reload after shutdown through Engine entry points.

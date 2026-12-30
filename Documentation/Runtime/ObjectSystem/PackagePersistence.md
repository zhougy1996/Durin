# Package Persistence

Summary: Define Engine-free reflected package capture, synchronous and asynchronous persistence, and staged file commit ownership.

Modules: Core, CoreDObject

Last reviewed: 2026-12-30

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
An empty destination fails with `InvalidPath`. File-only callers supply
the destination independently of the asset runtime. Engine resolves mounts
and prepares assets. Ordinary saves reject private prepared graphs.

CoreDObject submits a concrete `FPackageFileTransaction` to Core and owns
package completion. Engine supplies `IPackageSavePolicy` for metadata and
destination checks and Registry publication. Published metadata must match
the encoded asset order, export indices and dependencies.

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

Delta, Complete and Cook invoke the object's serialization entry point
once per retained export. Internal traversal and validation may use multiple
passes without repeating user callbacks.
Capture assigns local indices. Consumers resolve them through the returned
linker, including Outer and top-level asset links. The format writer orders
imports and exports by serialized path, remaps indices and assigns physical
bulk offsets. Only disk order is canonical. `ObjectPackage::ReadPackage`
provides detached read-back.

## Property type identity

CoreDObject interns immutable property types. Each `FPropertyTypeName` is a
process-local handle with a distinct empty state. Capture, schema inspection
and loading derive the same identity from the logical field descriptor,
preserving declared enum signedness, native Struct versions and fixed
dimensions. Reflected Bool and Byte keep distinct tags at every nesting
level. A native Boolean with an unsigned eight-bit descriptor uses U8 and
accepts only zero or one. Struct types identify
their owner without repeating the members. The pool owns exact UTF-8 qualifiers,
scalar metadata and ordered child handles. Published entries stay stable.

The [v19 tagged codec](../Assets/Packages/AssetPackages.md#tagged-package-codec)
writes descriptions inline, with no process-local indices. Both export and
Struct fields use `FPropertyTag`. Each tag carries its own type, so the reader
can decode sparse fields directly without a separate schema table.

Earlier v19 captures used Bytes for a reflected Byte and U8 for a reflected
Bool directly in a Map key or value. When binding those fields, loading
accepts exactly one byte for the former and only zero or one for the latter.
These legacy tags cannot distinguish an old one-byte Blob or numeric Map
entry with the same representation. New saves emit the declared leaf types.

The logical Archive keeps weak and owning references distinct. Both use the
same typed object index in v19. The package schema maps either wrapper to
that representation recursively, including Array elements and Map values.
The live descriptor selects the wrapper during deserialization. A type-default
Struct must serialize both kinds explicitly to preserve the saved indices.

Capture includes strong imports. Cook also includes weak
references, as does a cross-package link between exports with the same
logical outermost object. `FPackageCaptureOptions::ExternalPackageRoots`
provides save-scoped bindings from external top-level exports to that object.
Only live keys identify a shared root. Ordinary weak references resolve
against the completed import table during materialization, independent of
field order. Missing entries produce a null index. See the
[asset reference model](../Assets/Packages/AssetPackages.md#reference-model).

### Detached container storage

The following storage rules are local to `FContainerLayout` in
`DObject/PackageContainer.h`. Consumers should use its logical row accessors
when they do not need raw storage. The interned type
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

During capture, object policy selects fields, defaults, provenance and
dependencies. Bulk and element-wise transfers must agree on logical values,
canonical output and rejection behavior.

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

Capture calls `DObject::PreSave` once for each eligible object in the initial
traversal. A hook may add roots and children to this package. The new objects
join selection and dependency gathering without receiving a recursive PreSave.
A typed hook failure, removal, replacement, rename or reparenting of an
existing export aborts the capture. The authored revision includes edits
made by PreSave. Changes after that boundary remain dirty.

Engine prepares platform data for the frozen candidates. Export identity,
name, Outer, saved flags and eligibility must remain stable through capture.
An unreachable candidate can fail platform preparation. Filtered Cook skips
its serializer entirely. Changes in unrelated packages do not invalidate
the selection.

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

An authored save tracks the package modification revision at capture.
Pending, rejected and abandoned writes leave Dirty alone. On commit, the
package records disk exports and clears Dirty only for a matching revision
unless `bKeepDirty` is set. Newer edits stay dirty, including an Undo to
the previous disk state while a different snapshot was being saved.
Object filters, property filters, Cook and nonempty save overrides preserve
disk membership, digest and Dirty and emit no saved event.

After Core releases file access, update the package, attempt Registry
publication where applicable, then broadcast the saved event. A catalog
failure reports `PackageSaveErrors::PublicationFailed` with committed state.
A standard exception from a saved listener is logged and leaves the result
unchanged. A listener can read the committed file or save a different package.

Async saves require a running scheduler and an accepting GameThread executor.
File and asset saves share bounded capacity for pending operations and their
detached output. This budget does not bound peak capture memory. A snapshot
that cannot fit returns `PackageSaveErrors::TooLarge`. Temporary pressure or a
duplicate pending save returns `PackageSaveErrors::Busy` to a single submitter.
`FPackageSaveQueue` retains each enqueued request and its selection until
completion or cancellation. The caller advances the queue and reports the
outcome by input index. Temporary pressure preserves the captured revision
without another PreSave. Blocking progress waits only on required save tasks.
Accepted saves finish even if the submitting queue is destroyed.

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
Commit replaces the set, restoring prior files in reverse order on failure.
Successful replacement releases backups. Abandoning a staged transaction
cleans up its own stages.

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
| Commit succeeds | `Committed` | The replacement set is in place and released for reading. |
| Commit fails and restoration succeeds | `NotCommitted`, original error | Previous destination content was restored. |
| Rollback cannot restore a member | `RecoveryRequired`, error and retained `RecoveryFiles` | Manual recovery may be necessary; failure does not imply unchanged files. |
| Backup removal fails | `Committed`, warning and retained `RecoveryFiles` | Successful save. Do not retry the write. |

## Physical File Admission

`FPackageFileAccess` atomically admits a set of physical paths for shared reading
or exclusive writing. Tokens can cross threads and release without thread-affine
mutex ownership. Admission uses [Core comparison keys](../Core/FileIO.md#physical-path-contract)
on absolute, weakly canonical paths. Hard-linked files are rejected because
independent path keys cannot represent their aliases safely. Repeated read
paths share one reservation.

Staging rejects empty destinations and duplicate absolute lexical keys
across writes and removals. It takes no reservation. Commit resolves
the original destinations at admission. If fewer keys were acquired than
outputs, commit rejects the whole batch before replacement. Successful
admission holds through finalization or rollback.
Conflicts reject without blocking or retaining a partial reservation.
This is process-local cooperation, not an OS lock. Engine load, inspection,
resource registration and loose-resource reads participate in shared admission;
`TryReadPackage` reserves the main and companion together. Explicit bundles reserve
their complete destination set before publishing any member.

## Validation

`PackagePersistenceTests` checks saved bytes, dirty state, notifications,
capacity pressure, conflicts and recovery without Engine. `AssetPackageTests` checks Registry publication,
batch progress and reload after shutdown through Engine entry points.

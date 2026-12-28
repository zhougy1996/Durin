# Package Persistence

Summary: Define Engine-free reflected package capture, synchronous and asynchronous persistence, and staged file commit ownership.

Modules: Core, CoreDObject

Last reviewed: 2026-12-27

## Ownership and Entry Points

Authored replacement intent is independent of save emission mode and of
non-mutating save overrides. Its sole state/facade and validated restoration
contract are defined in [Authored Property Overrides](PropertyOverrides.md).
CoreDObject decodes the package tables and owns the shared event graph.
Engine's [object loader](../Assets/Packages/ObjectLoading.md) interprets
asset fields and binds live references. Detached reads require neither
the asset registry nor a running loader.

`DPackage::Save(FPackageSaveOptions)` and
`FSavePackageContext{Options}.SaveAsync(Package)` persist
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

`FSavePackageContext` owns effective `FPackageSaveOptions` and a shared
`IPackageWriter`. Both save paths prepare one operation that captures the package,
stages the main and bulk files, commits them and notifies listeners. The synchronous
path runs these steps inline without a scheduler. For verified saves,
`ObjectPackage::WritePackage` produces `FPackageMetadata` while encoding the
Registry section. The optional save result uses the serialized export indices,
asset order and deduplicated dependencies. Preparation passes it to the asset
layer on success. A captured Linker owns its logical metadata. Encoding
recomputes file facts after export remapping and bulk placement.
A verified commit returns a file stamp
even if backup cleanup fails.
`Capture` applies the save mode and archive target. `BeginWrite` transfers detached
file descriptors and buffers without recapturing objects.

`FSavePackageContext::Capture` uses the same [harvest and export path](Serialization.md#package-harvest-and-export-writing)
for all saves. Delta compares reflected properties with paired defaults during
export writing. Complete, cooked and substituted exports retain every selected value.
Capture returns `std::expected<void, FPackageCaptureError>` without diagnostic output parameters. Errors own
object/field identities, routes and numeric bounds, retain path, default graph, property identity,
property-value and snapshot causes, and preserve Archive code/path. Capture
publishes the Linker only on success. Internal container adaptation rejects missing
child descriptors and propagates recursive failures. `ToString`
owns prose; `ToError` converts a failed capture once into an owning
`PackageCapture` error, preserving identities, field routes and bounds.

`FObjectSaveOverrides` indexes non-mutating edits by object and reflected
property. An object entry without edits omits the whole subtree. A property
entry without a snapshot omits that property. Capture resolves the object
entry once on archive entry and releases restored values on exit.
Its mutation APIs return `std::expected<void, FSaveOverrideError>`
with owned object/property identities, exact layout/type mismatch facts, and
typed property-value or snapshot causes. Failed replacement preparation publishes
no new object entry or property override. `ToString` owns prose.

PreSave skips excluded subtrees in capture order. Selection after PreSave
inherits the retained parent's eligibility, so a newly transient parent
also hides its descendants. Cook preparation and validation enqueue children
only for eligible parents. References to selected exports use their capture
IDs directly. Transient references serialize as null. A hard reference to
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

Capture harvests strong imports in both passes. Cook also harvests weak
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

Capture allocates the packed span after checking the harvested count.
On little-endian hosts a reflected dynamic array of plain integers or
floating-point values can supply the entire span in one operation. This
requires contiguous random access and a direct element layout. Harvest
checks the count and depth without reading individual values. Export
copies the bytes and both passes advance the same logical scope positions.
Other archives retain element traversal, as do fixed arrays with per-index
save decisions, enums, custom accessors and non-contiguous containers.

Delta compares equal-length contiguous numeric arrays directly in native
memory when the element type uses bitwise identity. Signed zero and NaN
payload differences therefore retain the same meaning as for single
properties. The comparison borrows both spans without allocating a copy.
Ordinary property diagnostics still traverse elements to report the first
differing index.

Count and stride determine the storage extent. The writer validates shape
before traversal and the reader decodes into the same layout. The load
archive reuses one scalar scratch value because a scalar has no nested
scopes. Reference, bulk and override walks only need the explicit children.
The DAST v19 codec still emits typed values with variable-length integers,
canonical floating-point bits and canonical Map order. The packed memory
layout is local to the detached linker.

## Operation Lifetime and Completion

`FSavePackageContext::SaveAsync(Package)` returns
`Tasks::TTask<FSavePackageResult>` for Engine-independent file persistence.
Engine's `SavePackageAsync(Package, Args)` returns
`Tasks::TTask<FSavePackageResult>` with asset policy and Registry publication.
There is no implicit file-only fallback. Options are
copied at submission and must own their state or keep borrowed state alive until
the task and async-save owner retire. Every ordinary rejection returns a valid,
completed task containing the original error; no admission output or invalid-task
failure channel exists. A successful task execution can contain a failed save
result. Accepted admission alone is not successful persistence.

Before archive passes, capture invokes `DObject::PreSave` once per selected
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

Capture and live-object access run on GameThread. All asynchronous saves stage
detached output on the file I/O pool. The dependent GameThread task validates
and commits the staged files, then finalizes the write or rolls it back.
The task result includes any staging, commit or cleanup error. Dropping the
task handle leaves accepted work running through completion.

For authored saves, CoreDObject clears Dirty when protecting a captured snapshot unless
`bKeepDirty` is set. An uncommitted failure restores a previously dirty
package. Edits made during staging stay dirty. Only a committed save records
disk exports and broadcasts the saved event. Filtered, cooked and overridden
snapshots preserve authored state.

File-only and asset saves share `FPackageSaveOperation`. Its asynchronous
launcher schedules staging on the file I/O pool and a single dependent
GameThread task. The asset operation completes the file save and publishes
its Registry metadata in that task. The operation retains package and export
references until completion returns on GameThread. Reentrant submission and
drain during completion are rejected.

The shared owner admits at most 64 operations and 256 MiB of detached output.
Admission requires a running scheduler and an accepting GameThread executor.
Admission, host ticks and drains reclaim completed entries. A full queue,
temporary byte pressure or another pending write for the package identifies
a task the batch can wait for. A duplicate single async request returns
`PackageSaveErrors::Busy` immediately. The preflight checks for a slot before capture.
`QueueStage` checks the exact byte count on each submission attempt and hands back the blocking
completion on temporary pressure. Once accepted, the caller can observe the
disk event separately from the final GameThread task. A blocking batch waits
for any staged file and then completes its matching task. Waiting passively
on a collection of final tasks would block the thread needed to run them.
A single snapshot above the limit returns `PackageSaveErrors::TooLarge`.
The budget covers admitted buffers. Capture scratch and one deferred snapshot
per batch remain outside it because the encoder reports exact size only after
capture. Dropping a deferred snapshot restores any previously dirty state.

`DPackage::HasAsyncFileWrites()` reports disk work only, including protected
staging. `WaitForAsyncFileWrites()` snapshots admitted disk tasks and waits that
cutoff. It returns after those tasks retire and returns immediately for an empty cutoff.
A write callback must not wait for its own write. Publication and later submissions are outside this wait.
Domain I/O errors remain in typed save results,
independently of the worker task state. GameThread can wait directly on a final
save task and execute its publication once the disk prerequisite retires.

Headless hosts initialize the Game named-thread executor and explicitly call GameThread
`DPackage::DrainAsyncSaves(OutError)` to finish a submission cutoff through publication.
It returns `bool` with an optional owning diagnostic; it has no write-effect
state or recovery-file report.
Drain waits its cutoff's I/O, waits each publication directly, then reaps owner
records. Unrelated queued callbacks remain pending. Save admission and recursive
drain return Busy during drain. When a GameThread publication may be pending, callers must defer drain until
after the queue callback returns. A targeted wait can execute the publication on the calling stack.
This drain reports host-drain success, not aggregate save-domain success; inspect
individual results. It rejects reentrant publication callbacks. Shutdown closes
admission, drains saves and diagnostics, then tears down resources, objects,
modules and the task system. Engine and asset-runtime shutdown perform this drain; standalone owners must drain before shutting down
the scheduler.

## Commit and Recovery Boundaries

The file writer retains backups after commit. Finalization releases the backups.
Rollback restores the previous files when the transaction cannot finish. `FSavePackageResult::State` distinguishes `NotCommitted`,
`Committed`, and `RecoveryRequired`; an I/O error after content commit must not be
interpreted as an uncommitted save. Failed restoration retains backup files and reports their paths in `RecoveryFiles`.
Synchronous saving does not require an initialized task scheduler.

Core's reusable `IPackageWriter` creates isolated `IPackageWriteOperation`
instances. The file implementation uses `FFileHelper::SaveArrayToNewFile`,
`FFilePublicationStamp` and `FFileReplacement` for all package/bulk staging and
switching. Each input owns its bytes, expected destination stamp and distinct
staging/backup paths; an empty stage denotes removal. `Stage` returns
`FSavePackageResult`. It exclusively
creates each staging file and writes, flushes and closes it without an intermediate
replacement. Failed creation never grants ownership of an occupied path; failed
writes clean up only newly created files. After a successful write, `Stage`
checks its size against the input buffer and records its modification time, then
releases the buffer. `Commit` rechecks destination and staged stamps before switching
files in input order, `Finalize` releases backups, and `Rollback` restores files
in reverse order. The package writer owns this closure rollback exactly once.
`FFileReplacement::Publish` leaves its backup/publication flags intact on failure
and never restores a file independently. File inspection, rename and removal
return bool with optional native file errors, preserving operation, native code
and both paths until the owning domain converts the failure. Results retain committed/recovery-required state and recovery
paths. Destruction removes only owned stages and rolls back unfinished commits;
failed rollback or finalization retains recovery files. The enclosing operation
must drain staging before calling other methods or destroying writer state.

Staged checks use existence, size and modification time only; saving does not
read back file contents or compute verification hashes. These checks detect
common accidental changes, not tampering that preserves size and time, or changes
between inspection and rename. Internal staging files are trusted. Atomic write
error handling, destination conflict checks and rollback remain required.

Staged CoreDObject saves commit the companion before its main file and remove obsolete
companions transactionally. Engine handles batch ordering and publishes saved
metadata after finalization.

Two file renames are not crash-atomic. These primitives offer in-process rollback,
not persistent multi-file crash recovery. Cross-process writers require external
coordination; destination stamps provide optimistic conflict detection. Engine
reports manual repair paths and fences stale catalog entries. Asset mutation
jobs execute once; Engine does not persist journals or replay
interrupted jobs at startup.

### Writer Outcome Reports

`FSavePackageResult` is shared by staging, commit, finalization, rollback, and the CoreDObject and Engine save APIs.
The report retains an optional owning `Error`, the physical `State`, and
`RecoveryFiles`/`AffectedFiles`; no second save-result type or state translation
exists. Success is absence of an error. A successful phase is not necessarily a
committed save. File and capture failures convert once in their owning domains,
retaining operation, path, native error, field route and bounds as error context.
Propagation does not reclassify writer, encoding or capture identities. There is
no cached message or duplicate typed cause in the completion report.

| Producer / outcome | State and payload | Interpretation |
| --- | --- | --- |
| Protected commit succeeds | `Committed` | Backups remain until finalization or rollback. |
| Protected commit fails and restoration succeeds | `NotCommitted`, original error | Previous destination content was restored. |
| Rollback cannot restore a member | `RecoveryRequired`, error and retained `RecoveryFiles` | Manual recovery may be necessary; failure does not imply unchanged files. |
| Finalize fails to release a backup | `Committed`, error and retained `RecoveryFiles` | Content was committed even though cleanup failed. |

Both completion paths preserve staging errors. Commit, rollback
and finalization retain their observed physical state and recovery paths.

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

`PackagePersistenceTests` links only Core and CoreDObject. It covers Delta and
Complete, internal references, external bulk, byte-equivalent synchronous and
asynchronous saves, final completion, resolver admission, stale revisions,
competing destinations, stage corruption, dropped handles, bounded admission, host completion, staged
rollback, I/O failure and scheduler draining. Engine package and editor workflow
tests cover the higher-layer publication contracts.

# Package Bulk Data

Summary: Define reflected BulkData values, canonical DAST v11 placement, package-resource range access, and raw package segments.

Modules: Engine, CoreDObject, AssetRegistry

Last reviewed: 2026-11-28

BulkData is a reflected field contract. The field owns bounded logical storage
facts and optional memory; the package owns physical placement and integrity;
the asset family owns the meaning of the bytes. A BulkData value never stores a
physical filename, DDC key, target platform, asset schema, or source-control
policy.

For texture source data, the bulk content digest and logical size describe the
stored bytes (possibly Zstd-compressed), while `FTextureSource`'s canonical hash
and decoded size describe exact pixels. BulkData remains opaque; source codecs
do not add a package compression layer or change DAST v11. See
[texture source storage](../Assets/Packages/AssetDataLifecycle.md#texture-source-storage-compression).

## Runtime Field State

`FBulkData` has these observable states:

- Empty: zero size, no resource, and no allocation.
- Attached: unloaded immutable package-resource range.
- Loading: one admitted asynchronous range read.
- Resident: unlocked allocation whose package source remains available.
- ReadLocked or WriteLocked: one or more shared read locks or one exclusive
  write lock.
- Detached: resident mutable storage without a package source.
- Failed: attached storage whose latest explicit read failed and may be retried.
- Retired: a range whose package resource admits no new work.

Only Resident or Detached storage may acquire locks. Reading Attached first
loads an immutable snapshot. Writing is admitted only for Detached or Empty and
detaches shared storage before returning. Resize is legal only while
write-locked, uses checked `uint64` arithmetic, and may not exceed 1 GiB.
`AcquireRead` returns a move-only read lease or the exact package read failure.
Read admission distinguishes Acquired, Empty, Busy, Retired, and ReadFailed.
Empty/loading/write-locked storage rejects admission without changing state.
`AcquireWrite` requires Empty or Detached storage; violating exclusive write
ownership is an always-on contract failure. The write lease owns `TryResize`,
which rejects sizes above 1 GiB without changing bytes. Views are borrowed until
the lease resets/destructs, and a successful resize invalidates prior write views.
Lease moves transfer ownership; resetting an empty lease is harmless. Leases
retain their storage when the owning BulkData value is replaced. Copies may not
snapshot actively write-locked storage.

`GetContentRevision` is a transient nonzero generation for asynchronous admission.
Copies/replacement create a new storage generation; entering an exclusive write
lease advances it before bytes can change. Reads, lock release and unload/reload
of the same package range preserve it. Moves transfer it with the storage. It is
never serialized or included in portable content hashes. Owners compare it along
with object/configuration identity before publishing detached results, including
same-sized inline replacements whose range metadata is unchanged.

Matching release bookkeeping is private and uses development `check` assertions;
callers no longer expose unmatched unlock operations. `TryUnload` distinguishes
Unloaded, Busy, and NotResident without allocating an error string. Package I/O,
cancellation, and retirement remain recoverable outcomes, never assertions.

Copies snapshot metadata, resource ownership, and resident bytes but begin
unlocked. Immutable allocations may remain shared until one copy takes a write
lock. Moves transfer the snapshot and leave an Empty source. Every admitted
asynchronous request publishes exactly one terminal Success, Failed,
Cancelled, or Retired result.

Runtime field metadata is logical size, stored size, storage flags, segment
offset, alignment, and a package-resource handle. Current storage supports
flags zero, equal logical/stored sizes, power-of-two alignment from 1 through
4096, and an exact inline or external package range. Physical content identity
belongs to the package descriptor, not mutable runtime state.
`TryCreateDetached` and `TryAttach` return `expected<FBulkData, FBulkDataError>`,
with typed size failures and a retained range-validation cause. Failed creation
or attachment returns no value. Formatting is explicit at Archive and Cook
boundaries; read admission and its move-only lease remain separate.

## Editor Field State And Identity

`UpdatePayload` returns expected void; `TryCreatePackageBacked` returns an
expected owned `FEditorBulkData`, both with `FEditorBulkDataError`.
Failures distinguish payload limits, invalid instance/content identity, logical
size mismatch and invalid package ranges. Errors own identity and size context
and retain the typed range cause. Failed creation exposes no value; failed updates
preserve existing state, and successful updates keep the existing instance GUID.

`FEditorBulkData` is independent of `FBulkData` and has no lock API. It owns an
instance GUID, XXH3-128 content ID, logical size, and either immutable memory or
an immutable package-resource range. Copies retain a complete immutable
snapshot. `UpdatePayload` validates and owns the complete candidate before
atomically replacing content facts; failure preserves the prior value.

The content ID is XXH3-128 over stored opaque payload bytes, encoded
as little-endian `HashLow` then `HashHigh`. Empty bytes use the ordinary empty
span digest; there is no sentinel. Content equality uses content ID plus size
without loading. Instance identity is registration identity only and does not
enter equality or build keys. Updating an existing value retains its instance
GUID while replacing content identity. DAST v11 does not persist that registration
GUID: its runtime adapter reconstructs it from the stored content hash on load.
Thus in-memory storage recompression retains the instance GUID, but a subsequent
load may have a different registration GUID without changing source identity.

`GetPayload` returns an immutable owned/shared buffer request. Memory sources
may complete inline, but package sources use the same terminal contract through
the resource manager. A failure never erases content identity or size.

StaticMesh decoded residency is family-owned and separate from `FEditorBulkData`.
Releasing a geometry handle/cache never discards canonical memory-backed source
bytes. The persistent source retains its original reflected type and four wire
fields; moving their C++ declarations does not rename package declaring identity.
See [StaticMesh source ownership](../Assets/Families/StaticMeshBuilding.md).

The three Editor Bulk storage-inspection APIs return expected owned vectors of
`FPackageBulkStorageDescriptor` or `FFilePath`, with `FEditorBulkDataStorageError`.
Their errors own object identity, nested field names, depth/version and count/size bounds,
Archive code/path and filesystem path/error as applicable. Descriptor inspection
exposes a vector only on success; partially collected descriptors and paths
are not returned on failure. Asset and prepared-resource boundaries format storage
failures into owning unified errors with domain/code identity and diagnostic context.

## Package-Resource Ownership

`FPackageResourceRange` stores a ref-counted logical resource handle, offset,
stored size, flags, and alignment. Its validator checks flags, alignment,
overflow, caller limits, and the resource's validated segment extent. It returns
`expected<void, FPackageResourceRangeError>`, distinguishing missing resources, unsupported
flags, size limits, invalid alignment, misaligned offsets, and bounds failures.
The error owns the rejected offset, size, flags, alignment, limit and extent;
it does not retain the resource. The range owns no hash, GUID, DDC key, schema,
target, asset path, or physical path.

Only the loose backend stores the mounted `.dasset` path and derives the stable
`.dbulk` sibling. At package admission it validates the complete external
segment against the v11 Registry extent and XXH3-128 digest, every external
field digest, and zero alignment padding in one sequential pass using 64 KiB
scratch and the 1 GiB package limit. It then exposes immutable ranges from the
already validated Bulk Directory. Backup recovery uses a bounded-memory atomic
file copy. Metadata-only Registry inspection reads no segment bytes and does
not create a live resource.

`CreateOwnedPackageResource` copies a supplied segment and validates the private
copy against the package summary, field digests, ranges, and padding before
returning a handle. The caller must keep the supplied view stable during the
call. Subsequent lazy reads share bounded views of that owned allocation and
never open a file or consult the global resource manager. Creation failure
returns an error with no handle. Metadata and segment validators return expected
void; owned creation returns an expected `FPackageResourceHandle`, retaining typed
reasons, owned summary/entry snapshots, bounds, padding offsets and actual
digests. Pending preparation and registration results retain `BulkCause` and
format explicitly with `FormatPackageBulkDataError`. The owner must retire the resource before task-service
shutdown; completed buffers retain their bytes independently of retirement.
This entry point supports detached input capture but is not yet wired into the
Cook package loader, whose current loose resources still read live files.

The package read context now carries an explicit bulk resource through the v11
codec, linker, and authored load archive. External field decoding uses that
retained handle, never a fresh global resource lookup. Ordinary loose loading
passes the handle returned by registration; a caller loading captured metadata
can instead pass an owned resource. Missing resources fail graph loading rather
than fall back to current files or registrations. The caller must supply the
resource validated for that metadata generation. Nested object resolution and
rollback follow the optional dependency load policy described in
[Asset Packages](../Assets/Packages/AssetPackages.md); ordinary loading uses the live loader.

A read is admitted only while the resource is Active and its checked range is
inside the validated extent. Retirement enters Retiring, rejects new requests,
requests cancellation for admitted work, waits for one terminal result per
request, then becomes Retired. Package unload retires the resource before
withdrawing object publication; Engine shutdown retires all resources before
filesystem and task services stop.

`RegisterLoosePackage` returns an expected `FPackageResourceHandle` or a registration
error containing a stable domain code and owned diagnostic text. Generation validation
formats physical paths and file/Bulk validation details where the failure originates;
no generation variant or backend cause graph crosses the public boundary. Registration
never restores or deletes sibling files, including legacy `.durin-backup` files.
Asset loading adapts registration/storage failures to owning unified errors and preserves
their classification during propagation. Empty logical package identity is an internal contract violation;
invalid disk metadata remains a normal failure. Mechanisms do not log every propagated
error; operation boundaries decide presentation and recovery.

`FPackageResourceReadResult` carries a byte buffer or a read, task, or wait error;
readiness and cancellation belong to its request. `FBulkData::AcquireRead` returns
`expected<FBulkDataReadScope, FBulkReadError>`: only success carries a move-only read
lease. Empty, Busy, Retired, Cancelled, and ReadFailed are failure codes, with owned
diagnostic text. There is no parallel success flag or byte-bearing error field.
The lease cannot be default constructed. Moving transfers lock ownership;
resetting or destruction releases the lock.

The backend reports InvalidRange, MissingSegment, TruncatedSegment,
SegmentDigestMismatch, Cancelled, Retired, and IoError distinctly. A range read
checks before/after physical size and rejects a changed segment rather than
returning a mixed generation. Public read errors contain only a domain status and
owned diagnostic text. Range, size, digest, filesystem/stream and task/wait details
are formatted at their originating boundary, without exposing backend enums or
retaining task state. Rejected waits remain caller-local errors and preserve the
live request outcome. Runtime/editor Bulk adapters translate failures into their own
domain; mesh/source adapters retain only the failed read error, never its full result.

Loose-file range reads use `Tasks::LaunchTask` with `Tasks::ETaskThread::BlockingIO`. Owned and prepared snapshot
reads return completed requests holding views of the resident bytes.
Transforms launch ordinary Worker tasks with the input task as a completion
prerequisite. Their bodies receive the input's typed read result, including any read error or cancellation. Cancellation requests do not suppress
that body. Copied requests observe the same immutable framework result; repeated
`GetResult()` calls return the same bytes or error. Synchronously completed validation errors
remain immediate values. The request binding mutex/CV only coordinates resource
retirement with initial task installation; Core owns terminal result publication.
Request state retains task completion handles; accepted transforms participate
independently in scheduler drain. Task handles share the result directly; scheduler saturation
does not become an IoError in the request facade.

`FPackageResourceRequest::Wait()` shares one deadline across binding and task
completion. On the rendering thread it explicitly services the render-local
queue so an outstanding read or transform can receive its release signal.
Main render commands keep their batch order. `Wait(0)` polls without executing work.
A timeout returns false and permits a later retry. Invalid waits raise a contract diagnostic.
`GetResult()` waits for the original request and returns its bytes or its read error.
Forwarding transforms preserve backend and decoder diagnostics. Retirement and teardown
require confirmed completion.

`FPreparedPackageResource::Read` captures an unpublished main/bulk closure using
the existing package codec for construct-free main validation. It checks file
sizes against a retained-byte budget before allocating payload storage, then
validates the captured external bytes against the directory and segment digest.
`Prepare` accepts main bytes and directory facts already validated by that codec;
it is a storage primitive and does not validate the main schema itself.
Neither entry point constructs objects, registers resources, recovers backups,
or writes files. Each returns an expected owned closure; failure has no value.
Revalidation returns expected void. Errors contain only the preparation domain code
and owned diagnostic text. Budget, extent, digest, physical path and file-I/O context
are formatted locally, including storage and codec failures; no lower-layer result
or cause graph is retained in the public preparation error.

The prepared resource serves shared immutable ranges from retained memory, so
deleting or replacing a disk file cannot change a later lazy payload read.
Payload owners keep this storage alive after the preparation owner is released.
`Revalidate` rehashes main and bulk with 64 KiB scratch and checks main again after
bulk; equal sizes or timestamps alone never establish freshness. A caller still
owns save/edit admission and the final check-to-publication boundary. Storage
success does not imply reload admission or graph/runtime readiness. The retained
budget counts main and bulk bytes only; parser scratch, decoded object values,
reference plans, and runtime products require separate coordinator accounting.

## DAST v11 Authored Placement

CoreDObject receives BulkData as detached linker values. Each value includes
logical bytes, element size, power-of-two alignment, and explicit Inline or
External placement. The v11 writer owns placement; it never writes offsets,
handles, residency, or resource state back into the live field.

The package contains two physical payload domains:

- Inline Bulk is the ninth `.dasset` section and holds canonical aligned inline
  payload ranges.
- External bulk is one headerless raw `.dbulk` sibling containing aligned
  payload ranges and zero padding only.

Bulk Directory version 1 has one canonical record for every BulkData value and
binds its export/property identity, storage kind, offset, extent, element size,
alignment, and XXH3-128 content digest. Records use frozen linker order. Inline
and external offsets are relative to their respective segment starts. Empty
values have zero extent; a package with no external bytes has no `.dbulk`
sibling and Registry declares zero extent and a zero whole-segment digest.

Validation requires each record to resolve to one `BulkData` property tag and
requires its tag placement facts and byte content to match. Ranges are ordered,
nonoverlapping, correctly aligned, digest-verified, and separated only by zero
padding. Every byte in Inline Bulk and the external segment is consumed by one
range or required alignment padding; leading/trailing undeclared bytes and a
missing or extra stable companion are invalid. The raw companion has no DURF
envelope, nested metadata header, generation id, target, schema, or trailer.

The Registry section binds the external segment by exact extent and whole-file
XXH3-128. Header validation checks declared extent against physical extent;
complete package validation checks the whole digest and every directory range
before linker publication or object construction.

Runtime loose loading uses the resource-backed v11 reader. External linker
values carry only directory offset, extent, alignment, element size, and
content digest; they do not own payload bytes. Canonical main-package
validation reconstructs `.dasset` from those descriptors without emitting a
canonical `.dbulk` buffer. Full closure validation and mutation tools retain
the owning-byte reader when byte-for-byte external reconstruction is required.

## Cooked Projection

A cooked Archive dispatches `DObject::SerializeCooked`, supplies exact
platform/profile facts, filters editor-only state, and captures runtime
`FBulkData` into the same v11 linker value and placement contract. Detached live
fields remain detached while capture copies immutable bytes. The writer assigns
physical offsets only inside detached output.

`FCookContext::AddPackage(VirtualPath, Package)` carries canonical identity and
exact v11 main/bulk bytes through reachability, pruning, output planning, and
CMNF publication. Cooked load validates the closure first, then attaches
external fields to the package resource. Metadata load issues no range request;
first access requests exactly the declared range. There is no Cook-only package
raw-segment metadata grammar.

Family payload decoding borrows the acquired lease's exact span. The lease stays
alive until all borrowed regions have been interpreted into owned typed storage;
the caller checks payload completion and releases the lease before publishing a
replacement resource. The in-place family Archive contract does not change
BulkData's atomic load, residency or publication guarantees.

Opaque non-package Cook segments remain a separate explicit plan kind. They
are validated by their own extent/digest and are never passed to the v11 package
reader or misidentified as a `.dbulk` closure.

## Publication And Companion Ownership

Authored save snapshots all payloads into the detached closure and follows
[package publication](../Assets/Packages/AssetPackages.md#production-save-and-load), including the
distinction between pre-commit rollback and post-commit Registry reconciliation.
The prior stable segment remains recoverable until the new closure commits.
Inline-only saves publish no empty segment and remove a stale prior companion
only after the new main package is committed. Cook publication and rollback
follow [Asset Cooking and Publication](../Assets/Build/Cooking.md).

Move, duplicate, inventory, orphan detection, source-control closure,
and canonical resave derive companion ownership from validated v11 Registry and
Bulk Directory facts. A suffix scan is never authority. Atomic writes use unique `.tmp` siblings.
Package transactions use unique
`.stage.tmp` and `.backup.tmp` siblings for new bytes and rollback state respectively.
They are not authored companions. Success removes owned transaction files;
failed rollback retains backups and reports their paths for explicit repair.
Readers never infer recovery from a filename, and writers never clean up files
owned by another transaction (including legacy backup names). Git LFS
pointer text, absent content, truncated companions, and partial clones fail
closure validation and never publish a live package.

Editor deletion companion ownership reads current bounded Registry front matter
and checks the physical external extent. A nonzero declared extent owns the
normalized `.dbulk` sibling; zero extent does not claim a file by suffix alone.
The ownership query checks metadata and extent. Loading and mutation closure
validation also verify payload integrity.

## Qualification Budget

`FPackageAssetTests.FieldBulkClosurePreservesLazyReadsAndBoundedScratch`
checks a 4 MiB uncompressed external field without wall-clock acceptance gates.
Metadata load retains zero payload bytes and issues no range request; admission
reads exactly one segment extent with at most 64 KiB validation scratch. First
access returns one owned 4 MiB buffer through one exact request; ordinary save
preserves a 4 MiB headerless segment; unload returns the resource count to zero.

`FPackageBulkQualificationTests.FieldBulkClosureMeetsBoundedLooseFixtureBudgets`
retains the metadata-load, first-access, and save timing ceilings in the separate
`PackageBulkQualificationTests` qualification target. Run it explicitly with
`DevTool test PackageBulkQualificationTests --mode qualification`; routine selections do
not enforce these machine-load-sensitive timing ceilings.

## Related Documentation

- [Asset Packages](../Assets/Packages/AssetPackages.md)
- [Asset Data Lifecycle](../Assets/Packages/AssetDataLifecycle.md)
- [File I/O](../Core/FileIO.md)
- [Serialization](Serialization.md)

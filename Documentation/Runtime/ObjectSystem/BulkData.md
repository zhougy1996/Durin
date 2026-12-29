# Package Bulk Data

Summary: Define reflected BulkData values, canonical DAST placement, package-resource range access, and raw package segments.

Modules: Engine, CoreDObject, AssetRegistry

Last reviewed: 2026-12-28

BulkData is a reflected field contract. The field owns bounded logical storage
facts and optional memory; the package owns physical placement and integrity;
the asset family owns the meaning of the bytes. A BulkData value never stores a
physical filename, DDC key, target platform, asset schema, or source-control
policy.

For texture source data, the bulk content digest and logical size describe the
stored bytes (possibly Zstd-compressed), while `FTextureSource`'s canonical hash
and decoded size describe exact pixels. BulkData remains opaque; source codecs
do not add a package compression layer or change DAST. See
[texture source storage](../Assets/Packages/AssetDataLifecycle.md#texture-source-storage-compression).

## Runtime Field State

`FBulkData` has these observable states:

- Empty: zero size, no resource, and no allocation.
- Attached: unloaded package-resource range with an expected XXH3-128 digest.
- Loading: one admitted field read.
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
offset, alignment, expected content hash and a package-resource handle. Current storage supports
flags zero, equal logical/stored sizes, power-of-two alignment from 1 through
4096, and an exact inline or external package range. Attachment requires the descriptor's
nonzero content hash. Copies, eviction and retry preserve it. Detached bytes
get a fresh digest on save.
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
GUID while replacing content identity. DAST does not persist that registration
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

Package capture selects external storage only above 256 KiB and honors
`ForceInline` at every size. Capture checks source metadata, alignment and
resident content identity before copying emitted payloads into linker values.
The package writer assigns physical offsets in disk order, checks aggregate
segment limits and computes the digest of the assembled external segment.

CoreDObject can emit a flat directory of `FPackageBulkDataEntry` records
while decoding DAST values. One-based indices follow wire order across
exports, nested fields and elements, including fields later discarded by
schema binding. Each entry supplies placement, logical and stored sizes,
offset, alignment and content hash. Engine validates the directory for loose
binding and snapshot preparation. A cooked summary permits a large inline
field beside external fields because capture honors `ForceInline` and DAST
does not store the policy bit. Default authored validation retains the
256 KiB inline limit. Inventory uses shared views of the validated external
segment for exact duplicate comparisons. Inline entries need no companion.
A missing optional `.dbulk` is normal. Missing or corrupt required bytes
fail validation before the caller receives storage descriptors.

## Package-Resource Ownership

`FPackageResourceRange` stores a ref-counted logical resource handle, offset,
stored size, flags, and alignment. Its validator checks flags, alignment,
overflow, caller limits, and the resource's validated segment extent. It returns
`expected<void, FPackageResourceRangeError>`, distinguishing missing resources, unsupported
flags, size limits, invalid alignment, misaligned offsets, and bounds failures.
The error owns the rejected offset, size, flags, alignment, limit and extent;
it does not retain the resource. The range owns no hash, GUID, DDC key, schema,
target, asset path, or physical path.

The loose backend derives the `.dbulk` sibling from the physical package path.
Ordinary first load, prediction and partial restoration check the physical
extent, segment identity metadata and field layout under the package lease.
They read no companion payload unless a consumer requests a field. The 1 GiB
package limit applies. Metadata-only Registry inspection reads no segment
bytes and creates no live resource. Backup recovery uses a bounded-memory
atomic file copy.

Explicit `RegisterLoosePackage` checks the entire segment even on reuse.
One sequential pass with 64 KiB of scratch verifies the segment and field
digests and zero padding. Both registration paths share handle management.
A matching path, extent and declared digest let the
loader reuse the active handle without interrupting surviving exports. Failed
validation leaves the registration intact. The live package owns its registration
across partial restores. If a new package fails to load, marking it as garbage
retires its registration. The live handle stores no copy of the segment.
For the lifetime of surviving exports see
[Asset Residency](../Assets/Packages/AssetResidency.md).

The package read context carries an explicit bulk resource through the
codec, linker, and authored load archive. External field decoding uses that
retained handle. Ordinary loose loading passes the handle returned by
registration. A caller loading captured metadata can pass the resource from
`FPreparedPackageResource`. A missing handle fails graph loading. The caller
must supply the resource bound to that metadata generation.
Nested object resolution and
rollback follow the optional dependency load policy described in
[Asset Packages](../Assets/Packages/AssetPackages.md); ordinary loading uses the live loader.

A read is admitted only while the resource is Active and its checked range is
inside the validated extent. Retirement enters Retiring, rejects new requests,
requests cancellation for admitted work, waits for one terminal result per
request, then becomes Retired. A package that survives unload keeps its resource.
Engine shutdown drains all remaining registrations before filesystem and task
services stop. Holding a package reference across shutdown preserves the object
but cannot reopen a retired file resource.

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
checks the file extent before and after I/O. Raw subranges carry no integrity guarantee.
`FEditorBulkData` and `FBulkData` check the complete returned field size and
digest before exposing bytes. This includes async completion, reads after
eviction and save capture of unloaded fields. A mismatch leaves the field
retryable and prevents saving corrupt input under a new digest. A verified
resident copy can be reused. Writable detach clears the source identity.
Public read errors contain only a domain status and
owned diagnostic text. Range, size, digest, filesystem/stream and task/wait details
are formatted at their originating boundary, without exposing backend enums or
retaining task state. Rejected waits remain caller-local errors and preserve the
live request outcome. Runtime/editor Bulk adapters translate failures into their own
domain; mesh/source adapters retain only the failed read error, never its full result.

Loose-file range reads use the [Core asynchronous file interface](../Core/FileIO.md#async-file-reads).
The read retains the package access lease through its final extent check. Synchronous reads run on the caller.
Prepared snapshot reads return immediate views of resident bytes.
Copies of a request share its immutable result and cancellation state. Retirement cancels outstanding reads and waits for publication.

`FPackageResourceRequest::Wait(0)` polls. A finite timeout leaves the result available for a later wait.
`GetResult()` waits for the original request. `OnComplete` invokes a registered consumer once after result publication,
including on error and cancellation. Registration after publication invokes it immediately on the registering thread.
The callback receives a borrowed result and can copy it to retain the bytes.
A caller that needs a render-local pump can register a task event before entering its queue-aware wait.

`Transform` explicitly schedules a CPU task and forwards the input's typed result, including errors and cancellation.
The task participates in scheduler drain. Plain file reads work independently of CPU task scheduler startup and shutdown.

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

## DAST Authored Placement

CoreDObject receives BulkData as detached linker values. Each value includes
logical bytes, element size, power-of-two alignment, and explicit Inline or
External placement. The writer owns placement; it never writes offsets,
handles, residency, or resource state back into the live field.

The Values section stores each BulkData descriptor directly after its value tag.
In order, it carries storage (u8), size (u64), element size (u32), alignment
(u32) and an XXH3-128 digest. Inline bytes immediately follow the descriptor.
External values instead carry a u64 offset into the headerless raw `.dbulk`
sibling. The same layout applies to authored and cooked packages.

External ranges follow actual value serialization order. Offsets are relative
to the start of the external segment and include only required zero alignment
padding. The ranges must consume the entire segment. A package without external
bytes has no sibling and uses zero extent and a zero segment digest in the summary.

The full reader verifies payload hashes, external padding and the summary
segment digest. The metadata reader verifies inline data and external ranges
without reading external bytes. It retains each external offset, size, element
size, alignment and content digest for resource-backed loading. Writing requires
available payloads. Runtime admission verifies the external bytes before access.

## Cooked Projection

A cooked Archive dispatches `DObject::SerializeCooked`, supplies exact
platform/profile facts, filters editor-only state, and captures runtime
`FBulkData` into the same linker value and placement contract. Detached live
fields remain detached while capture copies immutable bytes. The writer assigns
physical offsets only inside detached output.

`FCookContext::AddPackage(VirtualPath, Package)` carries canonical identity and
exact main/bulk bytes through reachability, pruning, output planning, and
CMNF publication. Ordinary cooked load checks the main image and attaches
external fields to the package resource. Metadata load issues no range request;
first access requests exactly the declared range. There is no Cook-only package
raw-segment metadata grammar.

Family payload decoding borrows the acquired lease's exact span. The lease stays
alive until all borrowed regions have been interpreted into owned typed storage;
the caller checks payload completion and releases the lease before publishing a
replacement resource. The in-place family Archive contract does not change
BulkData's atomic load, residency or publication guarantees.

Opaque non-package Cook segments remain a separate explicit plan kind. They
are validated by their own extent/digest and are never passed to the package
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
and canonical resave derive companion ownership from validated summary and
BulkData descriptors. A suffix scan is never authority. Atomic writes use unique `.tmp` siblings.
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
The ownership query checks metadata and extent. Mutation closure validation
verifies payload integrity. Ordinary loading verifies external fields on demand.

## Qualification Budget

`FPackageAssetTests.FieldBulkClosurePreservesLazyPayloadAndRetiresResource`
checks a 4 MiB external field. The field stays nonresident through metadata
load and explicit access. The test compares the returned bytes with the source,
checks the saved segment size and verifies that unloading removes the package's
resource registration. Build tests count source reads in their fixture readers.

`FPackageBulkQualificationTests.FieldBulkClosureMeetsBoundedLooseFixtureBudgets`
retains the metadata-load, first-access, and save timing ceilings in the separate
`PackageBulkQualificationTests` qualification target. Run it explicitly with
`DevTool test PackageBulkQualificationTests`; routine selections do
not enforce these machine-load-sensitive timing ceilings.

## Related Documentation

- [Asset Packages](../Assets/Packages/AssetPackages.md)
- [Asset Data Lifecycle](../Assets/Packages/AssetDataLifecycle.md)
- [File I/O](../Core/FileIO.md)
- [Serialization](Serialization.md)

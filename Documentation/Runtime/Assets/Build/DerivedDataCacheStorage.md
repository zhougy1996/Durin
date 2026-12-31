# Derived Data Cache Storage

Summary: Specify Durin CB manifests, versioned value attachments, selective local cache queries, integrity checks, byte budgets, atomic publication, bounded diagnostics, and offline maintenance.

Modules: DerivedDataCache

Last reviewed: 2026-12-31

Build ownership and completion belong to the [build protocol](DerivedDataBuild.md).
This contract owns persistent storage, not asset assembly policy.

## Manifests, values, and query limits

Public cache requests use `ICache::Get`/`Put` with an owner and one status-bearing
response per item. Get/Put return void and consume move-only completion callbacks.
Callers decide fallback or continuation from Ok, Error and Canceled; backend
error categories and diagnostic text do not cross this request boundary.
Get failures preserve the requested key. Put responses return the effective
record, including an existing record retained by query policy. Synchronous hit/miss/error results, cancellation predicates,
per-query statistics, and dispatch handles are private backend concerns.

`ICache::GetChunks` uses the same batch dispatch and delivers one completion per
item. Each request addresses one value in a record by key and non-null value ID.
It can specify an offset, a maximum length, and an expected hash of the whole
value. A successful response reports the full value hash and the clamped range
length. Offsets at or beyond the value's end return an empty range. `SkipData`
checks existence and returns range information without payload bytes. The
current codec validates and decodes the selected whole value before returning
a shared view of the requested range. Other values in the record are not read.

`FCacheRecord` holds a key, opaque Compact Binary metadata and values sorted
by unique, non-null ID. Values can be references. Put requires resident data
for every value. The builder does not count logical bytes or impose product
quotas on the value table.

Persistent requests use `records/v6/<bucket>/<prefix>/<action-hash>.bin` manifests
and `values/v2/Content/<prefix>/<raw-hash>.bin` content blobs. Values share storage
across records and buckets. Private `CacheRecordStorage.h` owns `DDBM` schema 3:
a CB object inside a 16-byte binary header and XXH3-128 trailer. The
object requires `Bucket`, binary `Key`, opaque object `Meta`, and `Values`.
After CB validation, the decoder visits each manifest, value descriptor and
attachment once. It matches names in any order and ignores unknown fields.
The first occurrence of each known name supplies its value. All fields count
toward read limits.
Each value contains object-ID `Id`, `RawSize` and `Attachment`.
`RawSize` requires a nonnegative integer, including zero for an empty blob.
Either integer encoding is valid. The attachment
contains `Version=2`, `Algorithm="xxh3-128"`, `Namespace="values/v2"`,
and a binary 16-byte raw-content hash. Before reading blobs the cache checks
the manifest schema, attachment identities and strict value ID ordering.
The encoder writes the value array, descriptors and attachments directly
into the manifest CB buffer in a fixed schema order. It preserves the
producer's field order inside `Meta`. The manifest format has no separate
size quota. Core validates the entire body, including `Meta`, in one `TryLoad` call.
The same recursion guard applies to all Compact Binary inputs. Container
counts must match the fields encoded within their byte ranges.
Descriptor traversal and hash reads borrow the manifest bytes. The cache
retains `Meta` as an owning `FCbObject` sharing the manifest allocation,
rejecting a missing or non-object field. `FCacheRecord::GetMeta()` returns a
reference tied to the record. The cache never interprets fields inside `Meta`.
Full-record Get resolves and validates every value; missing required blobs follow
the normal build fallback path. The current namespaces isolate both manifests
and blobs from previous layouts. Old entries are cold misses. Online storage
does not read, migrate or delete them.
This is a Durin format, with no UE wire-compatibility claim.
`FCacheBlobIdentity` versions blob addressing independently of action/source
identity. Version 2 uses non-cryptographic hashes for accidental corruption
detection in trusted local storage. A shared or
untrusted backend requires a new cryptographic digest version and namespace,
including verification against raw bytes, before it can be admitted. Unsupported
attachment versions never alias a current path or alter existing action hashes.

Get owns an immutable `FCacheRecordPolicy`. By default it queries the manifest
and fetches every value. The builder accepts a base policy and ID-specific
overrides, sorts the overrides and drops redundant entries. Policies own the
overrides across asynchronous requests. Null or duplicate IDs, unsupported
flags and builder reuse are programming errors.

| Policy | Get behavior |
| --- | --- |
| Default | Fetch all values and return metadata. |
| Query with SkipData | Return metadata and descriptors after checking each queried blob exists; do not read or decompress its payload. |
| None plus Default overrides | Fetch the overridden values that occur in the record; leave other values as references. |
| Default plus a None override | Fetch other values and ignore that value's data availability. |
| Default plus a Query/SkipData override | Require that value's blob to exist, but leave its data as a reference. |
| Uniform None | Return a normal miss without storage access. |

Record query permission is combined from the base and value policies. Overrides
apply to values present in the manifest; an override is not a list of required
IDs. A typed asset consumer checks its own required values after querying.
Missing queried blobs return `MissingValue` without a partial successful record;
a missing manifest remains a normal miss. Presence checks use the same file-type
and bucket-containment checks as payload reads. SkipData does not validate blob
contents. `FBuildOutput::Load` preserves references for
unrequested values. A build session requests all values and rejects incomplete
responses before accepting a hit.

Get cooperatively checks borrowed cancellation at entry, between manifest/blob
reads, and after decoding. It returns `Canceled` without publishing a partial
result; a synchronous filesystem read or Zstd call already in progress finishes
before the next check. Optional borrowed `FCacheQueryStats` receives successful
read bytes, validated raw bytes, values read and elapsed nanoseconds on
success, miss, cancellation or error. Within one request, different value IDs with the same content identity and
size share a single read and immutable decoded allocation, including empty
values. Concurrent requests read independently. Each accounts for its own
successful reads and checks cancellation between synchronous operations.
`ValuesRead` counts distinct requested blobs.
`DecodedBytes` counts raw bytes actually validated once for each such blob.
Build product limits count every value descriptor, including repeated
references and unselected values. Raw views retain their encoded allocation;
compressed values retain one inflated allocation per distinct identity/size.

Engine's editor-only `ReadTexture2DCachedMips` takes an opaque cache key, selected
mip indices, target and cancellation. It performs a cache-only selected
value query with no source resolver or build fallback, validates the complete
Texture2D metadata/layout and deterministic error messages, and returns selected
immutable mip buffers with their original indices, format, and original mip count.
Indices are unique, bounded, and returned in ascending order. The result is a
separate `FTexture2DCachedMips`, never an incomplete `FTexturePlatformData` or a
successful partial build output. Missing required mips and target/schema failures
are explicit errors.

Each immutable `DDBV` schema 2 blob starts with a 64-byte header. The first
48 bytes contain the format header (raw or Zstd), raw XXH3-128 identity,
raw size and encoded payload size. A 16-byte XXH3-128 checksum covers only
those 48 bytes. The payload follows immediately and ends at the file boundary.
Small or incompressible values use raw storage. The writer uses Zstd level 3
only when it shrinks the data.

`FCompressedCacheValue::Load` verifies the header checksum and payload bounds.
It does not scan the payload. The caller checks `GetRawSize()` against its
policy before decompression.
Raw values share the blob allocation. For compressed values, `Decompress()`
allocates exactly the declared raw size and passes the entire payload to
`ZSTD_decompress()` once. The writer emits one frame. The reader accepts
concatenated frames and rejects truncated input, invalid trailing bytes and
output size mismatches. Both paths construct an `FValue` and compare its
raw content hash to the header. Each materialization hashes the raw bytes
once. Encoded changes that preserve the decoded content are accepted.
An explicit empty value is resident and has a blob with zero raw payload bytes.
Codec format and parameters do not participate in action identity.

The filesystem backend reads a manifest by record key and a blob by value
descriptor. It derives the content address and file size bound internally.
The file helper checks the opened file size before allocating. Writes use
atomic replacement within the cache root.
Put accepts a complete record with resident data for every value, including
content already on disk. A single policy applies to the whole record.

- `Default` keeps the existing record when its manifest loads and its blobs
  are present. When all value IDs, hashes and sizes match, the response uses
  the stored metadata and the caller's resident values. If the values differ,
  the normal read path resolves the stored record for the response. A miss,
  missing content or detected corruption allows replacement. Other lookup
  failures abort the write.
- `Store` replaces the manifest without querying the old one. Build uses
  this mode to replace rejected hits.

Cache instances in the same process serialize writes to a given key.
Put checks for a regular file at each distinct content address within the
cache bucket. It reuses present blobs without reading their size or payload.
Put encodes and atomically publishes missing blobs
before publishing the manifest. Concurrent writers can publish the same
content. A successful Put does not certify existing bytes on disk.

Payload reads verify the header, content address, raw size and decoded hash.
On a corrupt header, wrong content address or corrupt payload, the reader
attempts to remove the damaged blob so a subsequent Put can restore it.
If a loaded blob's raw size differs from the manifest, the query returns
`Corrupt` before decompression and preserves the shared blob. A decode
budget failure also leaves the blob intact. Offline Verify reports damage without changing files.
A failed write never publishes a manifest referencing that incomplete write.
Existing manifests remain visible when a replacement fails. Already published
blobs from a failed request may remain orphaned.

The online cache reads the complete manifest into memory with a 2 GiB
allocation budget. Put checks that the encoded manifest fits this budget before
publishing any blobs. Exceeding the budget returns `ValueTooLarge` and
does not mark the record corrupt. The blob decode budget is independent.
One read can materialize up to 2 GiB of distinct raw payloads. The reader
checks the remaining allowance before opening each new blob. Skipped values,
shared buffers and matching resident values supplied by Default Put require
no decoding. A record can therefore be stored and queried selectively even
when a full read would return `ValueTooLarge`.
The codec falls back to raw storage when compression cannot shrink the data.
This bounds each blob file by the descriptor's raw size plus the 64-byte
header, including empty values.
Optional synchronous `FCacheStoreStats` records successful read/write bytes
and per-identity encoding, reuse and publication counts.
Store failures retain a successful local output.

The cache retains unreferenced blobs. Writers do not collect orphans because
another writer may still be publishing a manifest that references them.
Clear the cache offline after readers, writers and editors have stopped.

Legacy namespaces are cold misses with no compatibility read or rewrite path.
Public record APIs expose generic records and values. Private adapters interpret
build records and implement manifests, compression, and attachment versioning.

## Bounded diagnostics

`GetCacheDiagnostics` snapshots process-local cumulative local-backend counters.
Totals cover structured Get hits/misses, corrupt/missing records, backend failures,
cancellation, invalid/over-budget requests, Put/store failures, physical read/write
bytes, decoded and encoding-input bytes, encoding/reuse counts, and summed Get/Put
nanoseconds. Build continuations separately count rejected schemas/records and
fallback attempts when local production is allowed. Async dispatch counts items
that start backend work. Each contributes the time from batch submission to
batch start to the summed queue duration. Backend failures log the operation, key,
request name and reason.
Canceled responses do not produce warnings. Injected test backends own their
physical I/O metrics; dispatch and fallback observations still apply.

The table retains at most 64 bucket names (each already bounded by bucket validation)
and one overflow aggregate. Snapshots copy bounded values; there are no per-key
histories, latency histograms, payload samples, storage scans, or worker threads.
Diagnostics do not participate in action keys, persisted records, cache policy, or
completion status. Observation allocation failure is ignored without changing a
cache result. Counts/latencies are cumulative sums, not percentiles, and do not
measure process RSS or whole-editor elapsed time.

`LogCacheDiagnostics` writes one Info-level `DDCStats` summary with Get/hit counts,
hit rate, Put count, and read/write MiB. Nonzero rejection, failure, fallback, and
cancellation counters are appended to that line. Full total and per-bucket counters
are emitted at Trace level; empty buckets (including the overflow aggregate) are
omitted. No output is emitted without cache activity. The Editor exit path and
the offline asset/Cook host call it after draining work and before logger shutdown.
Cook logs are under its output directory's `Logs/`; JSON Cook stdout is unchanged.
Other hosts may snapshot or log explicitly at a drained workload boundary. Offline
inspect reports encoded file-size totals separately; it does not read another
process's in-memory statistics or include unrelated root contents/directory blocks.

## Offline ownership and maintenance

Normal structured Get/Put and private storage access acquire shared nonblocking OS
ownership of `<root>/.durin-ddc-v1.lock`. The configured root's shared lease remains
owned by the process while idle. The next cache access after a drained root change
replaces that process lease; request-held leases span the complete record transaction.
Opening the filesystem backend binds it to one root for the record operation.
All manifest and blob accesses use that lease, including the existing-record
lookup during a `Default` put. A root change only affects subsequent opens.
In particular, a Put cannot expose its blob-before-manifest interval to maintenance.
The persistent lock file is not a PID marker and is never unlinked by maintenance;
OS handle close/process termination releases ownership without stale-lock recovery.
All participating users must implement this protocol. Stop older binaries and
external/manual writers before maintenance; removing/replacing the ownership file
or changing the configured root concurrently with cache work is unsupported.

`MaintainCacheStorage` and the Core/DDC-only `DurinCacheTool` use an explicit absolute
root, independent of process cache configuration. DevTool exposes `cache inspect`,
`cache verify`, and `cache clear` with explicit `--root`; all require exclusive
nonblocking ownership and refuse live roots or competing maintenance. Inspection
may initialize the ownership file on an existing root. Clear requires that marker
from a cache user or prior inspection. No active operation is canceled or waited on.

- Inspect reports `records/` and `values/` file counts/encoded sizes, including
  legacy namespaces; unknown root siblings are counted but never traversed.
- Verify validates current `records/v6` manifests, required blob identities/sizes,
  and every current `values/v2` blob, including orphans. It checks raw content as
  well as headers. Missing content, corruption, and unsupported files are explicit
  counts; unsupported/legacy files are preserved and do not produce a valid report.
- Clear preflights the complete recognized tree, refuses links/special files, and
  removes record files/directories before any value files/directories. It preserves
  unknown siblings and the ownership file. Cancellation or crash leaves cold misses
  or retained blobs; rerunning clear is safe. It never follows a recursive delete.

Scans default to 100,000 entries (hard maximum 1,000,000). Verification defaults to
256 MiB per input (manifest or blob), 1 GiB total reads and 512 MiB of uncompressed data
per blob (`--max-raw-bytes`). Verify checks the raw size from each validated
header before decompressing referenced and orphan blobs alike. Exceeding
this budget stops verification with `ValueTooLarge`.
Entry metadata is bounded
by the entry-count limit; at most 32 relative-path diagnostics are retained.
Limits, filesystem errors and cancellation produce an incomplete/error response,
never a successful partial verification. Filesystem reads/codecs already running
finish before the next cancellation check. Only explicit clear deletes content;
there is no automatic, online, age/quota, or selective orphan reclamation.

For a real workload baseline, keep the same project, inputs, target and DDC root;
record its initial offline inventory, run a cold Editor or Cook workload, retain
its drained `DDCStats` log, repeat warm in a new process, then inspect after both
processes exit. For Cook, reuse one output directory and use `--no-incremental`
when measuring DDC rather than skipping package preparation through Cook hits.
Do not clear an existing user cache for measurement: use a fresh output/cache root.
Summed DDC/queue times can overlap and must not be treated as wall-clock speedup.
See [command interface](../../../Development/Tooling/DurinDevTool.md#offline-local-cache-maintenance)
for invocation and report status.

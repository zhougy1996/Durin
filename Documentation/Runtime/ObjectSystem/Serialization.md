# Serialization

Summary: Define canonical byte archives, object-aware logical serialization, duplication, default-relative tagged exports, and authored override intent.

Modules: Core, CoreDObject

Last reviewed: 2026-12-31

## Archive And Object Serialization

Core owns the generic byte Archive in `Serialization/Archive.h`. It provides
canonical little-endian primitives, raw transfer, bounded span regions,
position/remaining-byte queries, sticky structured failures, format/custom
versions, counting and hashing Archives, and bounded string, buffer, sequence,
alignment and zero-padding helpers. `FArchiveState` carries direction, persistence,
Cook, editor-only filtering, bulk policy, purpose and target facts. Only archives
with the Seek capability support repositioning. Counting and hashing are forward-only.

`Serialization/MemoryArchive.h` defines `FMemoryArchive`, which owns the offset
and checks seeks through the end of the current extent. `FMemoryWriter` borrows
a caller-owned byte vector. It starts at zero unless explicitly opened in
`EMemoryWriteMode::Append`. Overwriting preserves the tail. Reserve changes
capacity, WriteZeros creates placeholders and Truncate shortens the extent
and moves to the new end. Save the end position before patching and seek back
afterward. Move or publish the vector only after checking for errors.
`FMemoryReader` borrows an immutable view. ReadRegion advances on success
and returns a view into that same storage. Keep the backing storage alive
and stable for the lifetime of all borrows.

Memory archives enforce separate limits on total bytes, individual transfers
and strings. Length-prefixed strings use a uint64 byte count and exact bytes.
Check the result of typed reads as well as exact frame consumption. A format
rejection can return false without setting a sticky archive failure.
`Serialization/BinaryFormat.h` owns the shared 16-byte family header.

`Serialization/BinaryEncoding.h` owns fixed-width integer encoding and decoding
with explicit byte order, checked random-access reads, unsigned VarInt and
signed ZigZag. VarInt uses the high continuation bit and low groups first.
Decoding rejects overflow, truncation and non-shortest forms before publishing
a result. Canonical archives and `Hash/CanonicalHash.h` use little-endian
integers, one-byte booleans and exact floating-point bits where applicable.
Hash words are written low before high. Each format owns any float normalization,
field order, versions and semantic validation. Persistent formats never write
native object representation, pointers, container capacity, ABI padding or
unordered iteration.

When a format carries separate name fields, pair `FName::GetPlainNameView()`
and `GetNumber()` with `FName::TryCreateFromPlainName`. The latter accepts
up to 1023 NUL-free UTF-8 bytes and internal numbers from zero through
`INT32_MAX`. Invalid input fails before interning. Plain `Actor_3` with
number zero and plain `Actor` with number four print alike but have different
identities. The text constructor still detects suffixes. Generic Archive
name transfer uses text. Package values use plain spelling and internal number.

DAST uses its own [package file summary](../Assets/Packages/AssetPackages.md#file-summary-and-tables).
The raw companion segment is bound by the package summary and BulkData
descriptors. Embedded family payloads and raw DDC values use their owning codecs.

### Structured archive values

`Serialization/StructuredArchive.h` provides one root slot over a
`FStructuredArchiveFormatter`. Consume a present slot with one scalar,
bounded string or byte buffer, byte, Blob, Bulk value, supported custom
Struct, record or array. Finish each child before advancing its parent.
Leaving a present slot unused, reusing a consumed slot or supplying the
wrong number of elements fails the underlying archive. Close the root
scope before testing for success.
The formatter shares that archive's direction, versions and first error.

`Serialization/BinaryArchiveFormatter.h` uses positional canonical bytes.
Records and required field names add no headers. Optional fields encode
a canonical Boolean before any value. A missing field has no slot to
consume. Array counts and bounded string and byte lengths use unsigned
64-bit prefixes. Validate counts before allocating destination storage.
Fixed arrays take their count from the declaration and add no prefix.
Both array forms require exactly their declared number of elements.
Binary object operations bind a local formatter to their object archive.
Hard references, weak references and soft paths dispatch through the
underlying `FArchive`. A plain byte archive rejects each operation with
`UnsupportedCapability` before consuming input or modifying the destination.

### Compact Binary

`Serialization/CompactBinary.h` owns Durin's bounded structured-value format.
It is local and makes no Unreal Compact Binary wire- or source-compatibility
claim. A field encodes a type byte, little-endian uint32 name length,
little-endian uint64 payload length, then exact name and payload bytes. The
supported kinds are null, bool, signed/unsigned 64-bit integer, 32/64-bit
float, length-delimited string, binary, 12-byte object ID, array, and object.
Arrays and objects preserve insertion order. Producers leave array elements
unnamed and supply unique, non-empty object field names. Stable bytes
require a deterministic write order.

`FCbField`, `FCbObject` and `FCbArray` hold shared immutable storage.
`FCbFieldView`, `FCbObjectView`, `FCbArrayView` and their iterators borrow
bytes. Keep an owner alive while using them, including any string or binary
views returned from fields. Loading validates the entire region before
publishing a view. The caller sets any byte budget before reading or
allocating the input. `FCbLimits` bounds recursion depth and field count.
`TryLoad` checks each name and payload against the remaining bytes in its
enclosing range before taking a view. It checks field types, scalar widths,
container counts and exact consumption of each range.
It skips name and string bytes without decoding them and accepts all
floating-point bit patterns, including infinities and NaNs.
Iteration exposes every field in wire order and
`Find()` returns the first match, even if its value is null.

`FCbWriter` writes trusted values into one buffer. Field writes and container
operations return `void`. Match `BeginObject` with `EndObject` and `BeginArray`
with `EndArray`. Closing a container fills in its payload length and field
count. `SaveObject` and `SaveArray` return the immutable value directly,
transfer the buffer and start a fresh root.

Names and strings are byte views with explicit lengths. The reader and
writer preserve embedded nulls and do not validate UTF-8. Schemas that
require UTF-8, null-free text or finite numbers check those constraints
when interpreting the corresponding fields. Writer assertions check naming
and container structure. The writer copies existing payloads without scanning
descendants. `FCbLimits` applies only when loading bytes.

Use `TryLoad` for external bytes. For local traversal, use `GetView()` on a
live owner and read fields through `AsObjectView()`, `AsArrayView()` or
`AsBinaryView()`. Each field view stores the decoded type, name length and
payload range. Read fields by value (`for (auto Field : ObjectView)`).
Each non-const `As*` call updates only that view's `GetError()`. Success
clears the previous error. A missing field or incompatible type reports
`TypeError`. An out-of-range conversion reports `RangeError`. Scalar reads
return the supplied default on failure, or zero, false, an empty view or
a zero object ID when omitted. Check `HasError()` immediately after a read
when the default is also a legal value. Empty strings and binary payloads
are valid. Lookup and iteration do not acquire a reference.

`AsInt8` through `AsInt64` and `AsUInt8` through `AsUInt64` accept either
integer encoding when the value fits. `AsFloat()` and `AsDouble()` accept
integer magnitudes below 2^24 and 2^53 respectively. `AsDouble()` widens
Float32. Reading Float64 as a float reports `RangeError`. Reading a floating
point field as an integer reports `TypeError`.

To keep a child, call `Find()` on an owning object or `At()` on an owning
array. The resulting `FCbField` shares the allocation. Its `AsObject()`,
`AsArray()` and `AsBinary()` results can outlive the parent. For a field
found during nested traversal, `FCbField::MakeView` pairs the validated
field range with its enclosing shared buffer without copying or reparsing.

Iterate object and array views directly with a range-based loop. The iterator
decodes the next header when it advances and returns the current view on
dereference. `Num()` reads the stored count in constant time. `Find()` scans
in insertion order until an exact, case-sensitive match or the end of the
object. `At()` rejects out-of-range indices and scans to the requested
element. Prefer one traversal for sequential access. None of these operations
allocates a field table.

### Persistent value serialization

Persistent values expose one bidirectional customization: member
`Serialize(FArchive&)`, free `Serialize(FArchive&, Value&)`, or an explicit
UE-style member taking a stable owner/context when the value cannot interpret
itself alone. Archive direction selects loading versus saving. A different
function is justified only for a materially different semantic layout such as
Cook streaming, not merely for the opposite direction.

Texture and StaticMesh payload customizations load into
caller-owned storage. A failed destination is destructible but incomplete and
must be discarded; neither the destination nor the cursor is rolled back.
Successful loading replaces all serialized sequences, including optional
streams that are absent in the new value. Save, discovery, counting and hashing
calls do not change persistent source values.

The owning DDC value or BulkData slot supplies an exact memory region and checks
`RequireArchiveEnd` before publication. Nested physical records consume their
declared extents rather than the remainder of an enclosing archive. Core
`ReadRegion` borrows contiguous input from a canonical memory reader without
copying; archives that cannot lend storage fail with `UnsupportedCapability`.
The caller must retain the backing buffer or lease through interpretation.
Payloads retain owned decoded containers, not borrowed input views. A live
replacement operation owns its detached candidate and publishes it only after
complete decode and validation; serialization does not add another candidate.
These rules do not relax transactional Blob, bounded-sequence,
BulkData, or package-loading contracts.

Stored extents and decoded allocation counts are independently bounded before
growth. Families preserve structured Archive failures through internal calls;
`UnsupportedTarget` distinguishes target/context conflicts from unsupported
wire versions. Existing external cache/build boundaries may classify these as
recoverable misses or operation failures. Offset/hash formats retain bounded
layout staging on save; borrowing input does not imply allocation-free decoding.
Texture and mesh payloads resolve stable target facts exclusively from the
Archive and are invoked as `Serialize(Ar)` or `Ar << Value`. Texture requires
Win64 and Game/EditorValidation; mesh requires Win64 and retains its independent
borrowed cancellation callback. Missing or unsupported target facts fail before
payload transfer. Stored target identities still require validation on load.

`FCountingArchive` and `FHashingArchive` accept optional `FArchiveState` and
`FArchiveVersionContext`, matching canonical memory archive context inputs.
Callers supply the same target, filtering, bulk policy and versions for counting,
hashing and actual writing. Purpose still derives persistence/Cook defaults.
Counting/hashing force the save direction and advertise only raw-byte and
position capabilities; capabilities supplied in the context are not inherited.
Omitted context preserves existing target-independent callers. No payload-level
explicit target fallback remains.

### Object archives and linker ownership

CoreDObject derives `FObjectArchive` from `FArchive`. The object archive
owns reflected field selection, property paths, object and value scopes,
reference policies and restoration intent. Core forward-declares the
reference types. Concrete archives implement the supported operations.

`FArchive::Preload(DObject*)` is a void virtual extension point, with no work in
the base byte/save archive. Core only forward-declares the object type and owns
no loading implementation. Engine's package archive routes explicit serializer
requests through the object's temporary loader/export binding; see
[object preload](../Assets/Packages/ObjectLoading.md#object-preload) for ownership,
routing, cycle semantics and publication boundaries.

Package save and load each bind a dedicated formatter to the operation's
object archive. Enter fields through declarations. Undeclared fields and
positional optional fields fail the operation. Missing declared fields
skip their visitor. An empty container still visits its field. A bound field
or Map side opens one child slot with no second named lookup. The
value scope releases the associated property path and package value.
Package formatters transfer typed scalars, names, strings and GUIDs directly
between slots and linker values. Bounded strings carry the allocation
limit to the reader. A type mismatch fails the operation. Only opaque
byte fields and independent binary codecs use raw transfers.

CoreDObject also owns the format-neutral construct-free package-linker
vocabulary in `DObject/PackageLinker.h`: checked null/import/export indices,
recursive serialized types, detached logical values, property tags, custom
versions, import/export records, and bounded table/path lookup. These records
contain no `DObject`, `FProperty`, AssetRegistry, Engine, or DAST-version
identity. Valid linker tables require in-range indices and valid Outer topology.

`DObject/CanonicalMapKey.h` is the sole low-level encoder for canonical Map-key
type tags, sortable signed and unsigned integers, zero-normalized IEEE floating
values, strings, names, GUIDs, enum storage, and Struct field framing. Both the
live reflected-property entry and construct-free decoded values use this
writer. Canonical traversal preserves key/value associations and orders tokens
by unsigned bytes, independent of iteration order.
A failed token build leaves the caller's prior output unchanged. The live reflected APIs return
`std::expected<void, FReflectedMapKeyError>`, with typed failure reasons, owned property identities,
array bounds, and an outer-to-inner property/index route. The detached package
API returns `std::expected<void, FCanonicalMapKeyError>`. Neither API accepts diagnostic string
outputs; Archive, snapshot, and Engine adapters format at their result boundaries.

`DObject/PackageFormat.h` owns construct-free DAST writing and bounded
reading. It consumes detached `FLinkerTables` without constructing `DObject` or
depending on AssetRegistry/Engine. BulkData placement is explicit detached input.
Canonical values, input validation, front-matter reads, complete closure reads,
and failure publication follow
[Asset package linker tables](../Assets/Packages/AssetPackages.md#linker-tables-and-canonical-values).
`WritePackage(...)` returns detached main and raw external-bulk buffers.
Use the buffers and optional registry only on success.

### Object state and field selection

`DObject::Serialize(FStructuredArchive::FRecord&)` transfers ordinary object state.
`SerializeObject(Formatter, Object)` opens one root record inside the caller's
object scope. The formatter's archive supplies direction and Cook policy.
The object scope may outlive that record during asynchronous
loading. A derived override calls its superclass exactly once on the same
record. The base walks reflected properties. Declare native fields with
`SerializeField`, `SerializeStructField`, `SerializeArrayField`,
`SerializeSequenceField` or `SerializeBulkField`. Use `VisitField` for a bounded
or specialized slot operation. Obtain purpose, versions, preload access
and failure reporting through `Record.GetArchive()`. Independent payload
codecs keep their byte archive signatures.

For reflected fields, the archive selects the field and source, opens the
slot and frames fixed arrays. Within CoreDObject, `FProperty::SerializeItem`
checks the selected container and notifies the archive before calling the
concrete field's virtual `SerializeValue`. The item retains the container and
index so generated accessors remain effective. Structs and dynamic containers own their nested
value transfers and commit rules. They reuse the active archive for nested
fields, elements and references. Snapshots use the same value operations.

Missing or duplicate base calls and unbalanced scopes fail. Package
serializers cannot enter another export. Except for Duplicate, repeated
declaring type and field name pairs fail within a record. Closing that
record releases its sibling identities. Container slots advance in order.
Each reflected Map entry holds a typed key followed by its value. Writers
that require canonical order reject duplicate canonical keys. A numeric bulk
transfer preserves the values, order and logical limits of individual visits.
Duplicate retains paths for diagnostics and replays positional
bytes. The serializer remains responsible for matching order and meaning.

The active chain identifies fields by declaring type and name. The next
structured element supplies the index for the corresponding property path.
Map keys and values share one row index and distinct selectors. The chain
borrows no schema or source storage. During field selection,
`FArchiveFieldView` carries a reflected property and its effective source
or a native descriptor. Materialize an owned schema with `MakeDescriptor()`
only when needed. Unwind the path even after a transfer fails or throws.

Object and reflected Struct fields follow the same selection rules. Duplicate
normally uses live values. PIE can replace a selected array element
without changing its siblings or the source. A package save override
cannot substitute a single value for a fixed array.

Resolve raw object pointer policy before opening the field. Tagged packages
reject raw object pointers. Transactions and explicit reference snapshots
can carry them. Positional walks that omit raw pointers still preserve the
number of elements in a container.

The persistence save-selection predicate omits `Transient` fields and deprecated
fields outside their migration window. Transaction-purpose archives instead
include Transient and exclude NonTransactional/Deprecated fields. It additionally omits a
reflected `DPROPERTY(EditorOnly)` when `Ar.IsFilterEditorOnly()` is true.
`EditorOnly` is persistence policy, not layout or behavior compilation: ordinary
authored packages, duplication, editable copy, snapshots, and transactions keep
the field unless their Archive explicitly selects filtering. The same predicate
is applied at object fields and at every reflected Struct fallback field, so a
Struct nested in a fixed array, Array, or Map value cannot bypass the policy.
The owning container field selects whether its complete value participates;
container elements do not carry a separate policy.

Purpose selects Discovery, ObjectGraph, Duplicate, PropertySnapshot, Transaction,
EditableCopy, AuthoredPackage, DerivedDataKey, DerivedDataPayload,
CookedPackage, CookedPayload, or BulkData. Capabilities describe raw byte
access, canonical Map order, remaining-byte and position queries, and
custom versions. Reference operations dispatch directly to the archive.
Discovery supports independent tools such as reference repair.
Package saves use the authored or cooked purpose throughout export capture.
Serializers leave persistent state unchanged.

`DObject::Serialize` remains the ordinary authored/object-state entry.
`DObject::SerializeCooked(FStructuredArchive::FRecord&)` selects the target projection.
Its default calls virtual `Serialize` with the same record. A cooked package
Archive selects `SerializeCooked` during capture and cooked load, and supplies
persistent/Cook/editor-filter and explicit target facts. Overrides call the
appropriate base entry once per visit and do not
mutate the live graph, package dirty state, build state, diagnostics, or
residency. Cooked native fields absent from reflection are admitted only as
provisional compatibility candidates; the exact cooked Archive manifest and
complete field consumption validate them before publication. Cooked loads do
not restore authored-override intent.

Package loading matches reflected fields by owner, name and compatible type.
Serializers must not rely on arbitrary lookup order or revisiting earlier
fields. A missing optional field leaves its destination at the applicable
baseline. Consume each admitted field once. Only removed fields may remain
unread in authored packages. Cooked packages require full consumption.

Honor omitted-member callbacks and inherited reference checks. Native
fields match the declared name and logical type within the active record.

Dependency selection, object serialization and override restoration must
agree on the route for a normalized declaring type, field name and stored
type. Reject collisions between admitted identities and incompatible types
before PostLoad or publication. The loader may resolve a field when it is
consumed if its identity was not needed earlier for dependency selection.
The same name can select a current property in one array element and
a historical conversion in another. The loader compares type parameters
directly, including nested Array and Map types. Native fields still supply
their descriptors on each call. Native Array and Map parameters must match
stored Struct versions even for empty containers. The reflection catalog
uses the same type identities and compatibility rules as loading. Text
signatures are derived for diagnostics and Cook dependency records.

`FPropertyTypeName` identifies the serialized value independently of C++ layout.
A linked property supplies the interned handle directly. Native fields use
the same factories and identity rules. Ordered child handles describe Array
elements and Map keys and values. A fixed array stores its extent once as
a numeric type parameter. Enum storage retains width and signedness.
`FArchiveFieldDescriptor` carries the declaring type, field name, type handle,
native transaction version and property flags. Struct format versions belong
to the Struct type, including when a container has no elements.

Raw bytes require explicit Archive support and, for a structured
package archive, an active field with a byte logical type. A byte consumes
one byte. Bounded byte buffers and Blobs retain their length prefix. Bulk
uses its semantic operation. Tagged Structs require declared fields.
Independent payload codecs continue to use their own byte archives.

`FArchive::SerializeByteBlob(...)` is the canonical owned binary-buffer
operation. It transfers a little-endian `uint64` byte count followed by the
exact bytes, rejects values above 1 GiB, validates the remaining input before
allocation, and loads into detached storage before replacing the destination.
Reflected `FByteBuffer` uses this operation and the logical `Bytes`
descriptor. Structured package framing may add its own record length, but must
not reinterpret the Blob contents or persist vector capacity/allocator state.

`FSharedByteBuffer` is Core's immutable, copy-shareable byte owner. It exposes
only an `FByteView`; replacement constructs a new allocation. Archive BulkData
serialization receives the field value plus explicit owner, element size,
alignment, storage policy, and Cook index. `Inline` transfers bounded bytes,
`Skip` performs no transfer, and `External` requires the owning Archive adapter
to capture or attach a logical package range. Core never resolves asset paths or
files. Runtime BulkData metadata is non-semantic and does not participate in
authored identical/default comparison; editor payload size and content identity
form the atomic authored logical value.

### Failure and publication ownership

Object, field, array, and Map scopes maintain a structured diagnostic path.
`FArchive::IsError()` reports sticky failure state for both reading and writing.
`SetError()` records an ordinary error; `Fail(...)` additionally supplies a typed
code and captures the current field path. `SetCriticalError()` also sets
`IsCriticalError()`, without replacing an earlier diagnostic. Core byte-transfer
truncation and extent overflow are critical failures. Later operations cannot
clear or replace the first failure, or downgrade a critical error. Unlike UE,
Durin does not expose error-clearing APIs: current object-loading adapters have
no supported recovery boundary at which partially applied state can resume.
Unsupported capabilities and types, malformed or truncated
payloads, invalid references and paths, unsupported versions, serializer
contract violations, and scope errors therefore abort the owning operation at
a stable path. The consumer owns construction, publication and cleanup.
A failed read can leave partial writes inside the current Struct, Array or Map,
including when a nested value or `PostDeserialize` fails. Storage must remain
safe to destroy. Callers must discard or restore the affected value before
using it. Package loading discards failed private candidates and protects
existing residents under
[loading failure ownership](../Assets/Packages/ObjectLoading.md#loading-failure-ownership).

The semantic reflected-value layer is shared by duplication,
property snapshots, editable copying, and authored-package Archives. Hard
references are delegated to the selected Archive and are never persisted as
process addresses. Soft references transfer only their bounded logical path.
Invalid decoded soft-reference paths retain an owned `FObjectPathError` in
`FObjectArchive` and through snapshot, property-copy, and graph results, alongside
the Archive code and field path. The destination path remains unchanged.
Serializers keep their `void` contract: the Archive records the first failure
internally, and the owning operation checks it before publication. Individual
field callers do not need to propagate a second result. Formatting occurs in
domain result formatters and `FArchive::GetError()`; no common diagnostic result
wrapper is required.
Map writers that advertise canonical ordering use stable logical key tokens, so
supported Maps do not depend on bucket or insertion history.

### Default-relative tagged properties

Each relative export is paired with its own default graph. References to
corresponding template objects compare equal even when pointers differ.
Filters and substitutions take precedence over default comparison.
A fixed array shares one omission decision across all elements. Its tag
preserves the dimension and element type, including reflected Bool elements.
Persistent identity uses exact name spelling, serialized soft paths,
bitwise numeric identity and canonical Map keys. Floating-point keys
normalize zero. Editor identity retains its own name and lookup semantics
and reports canonical key paths.

Ordinary Struct members inherit their corresponding parent defaults.
A registered `Identical` operation controls omission of its Struct.
Required or overridden descendants
keep the enclosing patch even when identity would otherwise suppress it.
Native named fields have no reflected default container and remain complete.

A reflected Blob is one atomic logical `Bytes` node regardless of byte count.
Equality is size plus exact byte equality and a changed or forced Blob emits as
one complete field. It has no indexed authored-override paths. Archive
field-count limits count the field once. Package-size and
allocation byte limits remain independent and authoritative.

A reflected authored-bulk value is a distinct atomic logical `BulkData` node.
Property identity compares logical size and verified content identity, never domain
schema, physical placement, or authority state. Multi-megabyte values still
contribute one Delta decision. Complete exports copy the payload directly.

DAST preserves field ownership from the Archive declaration. CoreDObject
emits canonical tagged values and specifies inline or external placement
for each BulkData field. Saving never writes offsets, handles, flags or residency back into
the live value. Complete package validation binds every range and segment before
Engine applies the linker. Section extents, placement, and generation remain
physical package concerns rather than reflected semantics.

Engine's private bounded manifest codec is not an Archive implementation.
It serializes only explicit little-endian fixed-width integers, GUID words, and
exact byte spans for CMNF physical framing. Archive continues to
own semantic object/value serialization, purposes, defaults, and reflected
field traversal; physical-container helpers are not public and do not admit
native structure layouts.

In `EPackageSaveMode::Delta`, fields compare with the paired class default
object, including the corresponding default subobject. Ordinary Structs pass
the paired default field down recursively. Arrays, fixed arrays, and Maps
compare as whole values. Once emitted, each container replaces its contents.
All elements, keys and mapped values are complete, including nested Structs
and containers. Array order is significant.
Forced replacements also emit complete descendant values.
Dynamic owned roots establish their own class-default correspondence.
`AlwaysSerialize` reflected fields bypass default omission and emit a complete
value with ordinary provenance; required wire version sentinels use this flag.
It does not allocate an authored-override ledger. Required descendants also
keep their enclosing values present. Signed enum capture retains the underlying
signedness, so negative and positive enum changes participate in delta comparison.

DAST v21 carries an export baseline byte and a baseline byte before each Struct
value. Mode 0 starts from constructor defaults and requires complete data.
Mode 1 patches the initialized parent value only for a Struct field with an
inherited baseline. Complete subtrees and container elements reject parent
patches. Other baseline codes are invalid. Each present field retains its own name,
type, provenance and value. All stored fields, including removed fields,
must pass wire identity, shape and canonical ordering checks. Validate bounds
before accessing data. A wire failure rejects the package even if the
affected field has no live destination.

An omitted container follows changes to the paired class default. A stored
container retains the saved values when native initializers change. New fields
absent from an older schema start with constructor values. Ordinary omission
creates no override marks. Per-element override editing remains deferred.

Authored loading copies reflected defaults for delta exports from the paired
CDO/default subobject before applying saved fields. Both hard and weak references
to paired templates are remapped to loaded skeletons. A template weak reference
without an exported instance is cleared. An unmapped hard template reference
fails initialization. Native object fields are emitted completely because they lack a
reflected default-copy contract. An instance can emit a native field absent
from its CDO.
Only reflected properties can carry authored replacement intent. Failure discards the unpublished graph. Cooked packages keep
complete values and do not require CDO initialization. This initialization
copies values only, never authored override state or PostLoad notifications.
A Struct with derived caches must invalidate them in PostDeserialize when
reflected fields change; FTextureSource detaches its decoded mip cache there.
Ordinary saving selects delta mode; explicit complete exports skip default
initialization. Missing constructor-created default children reject delta saving.
Missing defaults, unsupported identity, graph or archive failures,
duplicate fields and limit violations return a typed diagnostic.

### Package harvest and export writing

Package saving selects Delta only for authored saves without
per-save substitutions or omissions. `EPackageSaveMode::Complete`, cooking and
nonempty save overrides bypass default pairing and comparison.
Harvest and writing share field selection and version declarations.
The [export callback contract](PackagePersistence.md#ownership-and-entry-points)
applies across modes. A filtered Cook starts with all eligible top-level
assets. A local reference schedules its target and any missing Outers.
Local references must resolve even in cycles. Retaining editor data
includes every selected candidate. Only serialized objects contribute
references, payloads and version declarations.

Sibling fields must be unique. The active archive checks native descriptors,
parent scopes, container counts and positional elements. Native fields
always supply their own complete value.

In Delta saves, only retained fields contribute soft dependencies.
An inherited hard target can still be a package dependency. Omitted bulk
must have valid source data. An empty default container has no required
elements, even when its element type declares required fields.

Preserve Map key/value associations. DAST requires canonical key order
and rejects duplicate canonical keys, including in edited tables.
Name tokens fold ASCII case and include the internal number. Struct tokens
use dense member ordinals in field name order within their declaring type.
Count logical keys and values toward archive limits regardless
of storage layout. See [detached container storage](PackagePersistence.md#detached-container-storage).

Malformed shapes, unsupported reflected custom Structs, limit violations and
changes to the selected exports during serialization fail capture.
Complete Struct values have a Complete baseline. Only existing reflected
replacement boundaries carry Forced provenance in authored packages.
Cook ignores authored intent.

### Authored Override Intent

The immutable `FOverriddenPropertySet`, `FOverridableManager` facade, durable
replacement semantics and restricted load restoration are defined in
[Authored Property Overrides](PropertyOverrides.md). Ordinary Explicit values,
Forced complete-field intent and Complete emission remain distinct.

### Struct Serialization and PostDeserialize

Structs use the shared reflected save-selected field walk by default. A declared
`FDStructOps::Serialize(FArchive&, void*)` callback replaces that complete walk
once per value for purposes that admit a custom codec. Package capture
requires complete reflected Struct fields and rejects custom byte codecs.
Loading honors the selected Struct baseline. After the complete field walk
or custom serializer succeeds, an optional `PostDeserialize` callback receives
the Archive purpose and source format version and returns `std::expected<void, FObjectValidationError>`.
Failures retain the Struct identity,
source version and module-owned cause through Archive/snapshot results.
Rejection fails the read. Hidden GC references remain the separate
responsibility of `CollectReferences`. A custom
Struct serializer whose reflected schema contains an `EditorOnly` field cannot
claim automatic editor-only filtering; a filtering Archive rejects that bypass
until the serializer honors `IsFilterEditorOnly()` itself or the Struct returns
to complete reflected traversal.

### Duplication and Graph Validation

PIE duplicates of the same class can share an immutable authored override set
when every replacement boundary resolves to a persistent reflected field of
the recorded declaring type. Nested paths must traverse reflected structs
with complete authored fields and the default field serializer. Editing either
object publishes a separate set. If any path needs native serialization to
resolve it, the entire set goes through destination validation before publication.

For a duplicate root with no requested name, duplication preserves the source name when moving into a different Outer where that name is available. Copying under the same Outer or into an occupied name generates a new name. Nested copies preserve their source names under the new root. An explicit destination name follows the ordinary named construction contract.

Duplication and asset package loading both invoke the read-only
`ValidateLoadedObjectGraph` hook after restoring values and Outer links and
before PostLoad. The hook returns `std::expected<void, FObjectValidationError>`
with owned object identity and an optional module-owned typed
`IObjectValidationCause`. Material adapters preserve typed program diagnostics.
Long-lived content uses the field-tagged `.dasset` contract described in
[Asset Packages](../Assets/Packages/AssetPackages.md).

`DuplicateObject(...)` returns `std::expected<T*, FObjectGraphError>` (with
`DObject*` for the untyped overload). Success contains the non-null duplicate. Failures retain Archive/property causes, authored override
reason/path, or the complete graph-validation cause. The optional source-to-copy
map is cleared on entry and published only after success. Material graph command
and program errors retain an owned duplication cause; pending asset-operation
and Play error adapters format explicitly. Duplication uses purpose-specific
save and load Archives internally over the same virtual entry. A duplication operation registers all
explicit sibling roots before writing. It pairs constructor-created defaults
by name and exact class under the mapped parent. A live name collision at an
explicit destination or a class conflict fails before publication.

One writer appends to one buffer. Each hard or live weak reference can add
a source and missing Outers up to an already mapped parent. Each entry is
written once. An unrelated inner has no lifecycle work just because of its
Outer. The reader uses the final mapping to redirect source identities.
Both archives use process-local `FObjectKey` values for this operation only.
Each entry records its end offset. The reader must consume exactly that range
and cannot read into the next entry.

External objects remain shared and expired weak references become null.
PIE clears weak references into a foreign World and rejects hard escapes
to it. The same boundary applies to separately streamed roots supplied via
`FObjectDuplicationParameters::PIEGraph`, including references to their
descendants through native serializers. Only PIE mode accepts this selection.
A PIE owner can supply a detached reflected field value
per source object. The writer emits the replacement in the normal field slot
and the reader follows the ordinary layout. Only actual copies enter the
counterpart map. Sharing a PIE package does not exempt a foreign World or its children.
A soft path never triggers discovery or loading. A resolved path changes
only when its target has a copy with a representable asset path.

For PIE, Actors serialize temporary references to non-transient owned
components before reflected fields, including components without a field
pointing to them. PostLoad rebuilds live ownership. Transient generated
components still follow Actor construction.

Duplication validates all copies after replay and ledger restoration, before
any PostLoad. After discovery stops growing the entry array, the operation
links those entries by Outer depth. It visits each entry once in descending
depth and preserves discovery order within a depth. Components finish
before Actors and Actors before the Level even when discovery interleaves
branches. It checks the root and object generation
before each call. Root retirement fails the group before publication.
All live copies complete PostLoad before publication.
`DuplicateObjectGroup` exposes only atomic sibling duplication. Editor Actor
commands use [in-memory import](../../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands).

`StaticDuplicateObjectEx` merges actual source-to-copy pairs into
`CreatedObjects` on success. Existing entries do not seed discovery or
receive callbacks. Failure leaves this output untouched.

`FProperty` value construction/copy and `FReflectedValueStorage` operations return
`std::expected<void, FPropertyValueError>`. Errors own property and Struct names, the requested array
index and dimension, layout facts, and the failed operation. Missing inputs,
unavailable operations, invalid storage, and copy exceptions are distinct codes.
No diagnostic-output overload remains. Copy failure context survives detached
storage cleanup; failed attempts to construct into live storage preserve its
value. Pending Archive and editor contracts format explicitly at their adapters.

Ordinary property snapshots record serialized hard references as the writer
assigns object IDs. For each outermost struct value encountered, including
array elements and map entries, the writer also visits the struct's linked
member schema and native collector. This covers references omitted by the
serializer. The writer appends missing keys after serialization to preserve
the IDs in the byte stream. Snapshot capture needs no temporary GC schema
for the selected property.

Transaction snapshot capture opts into `EArchivePurpose::Transaction` through
`CapturePropertyValuePayload(..., true)`. The payload preserves that mode during
restore, and `FArchive::IsTransacting()` exposes it to serializers. Reflected
transaction fields include Transient and exclude NonTransactional/Deprecated;
ordinary snapshots retain their existing policy. Struct restore seeds omitted
transaction fields from their current values. Hard-reference tables include the
serialized transaction fields, so excluded fields do not acquire history retention.

`FTransactionObjectState` uses a nonpersistent object Archive and invokes virtual
`DObject::Serialize`, including named native fields, rather than expanding Modify
into independent reflected records. It owns canonical bytes, field ranges and
schema/version evidence and a single object table for hard and weak fields.
Weak fields capture the registered generation and load an unresolved target as null.
Soft references remain paths. Collector traversal is
explicit and creates no per-snapshot roots. Direct construction-owned generated
members are excluded under a stable capture policy.

State captures Name, exact Outer and owning package, class identity and original
object flags. Loading applies the recorded `Transient` bit and leaves current
visibility, lifetime and recording eligibility flags intact. Events expose the
complete captured flags. Ordinary loads verify the target, class and template eligibility, check a changed
Outer before moving the object, and validate external hard references at the field.
Diff checks the recorded reference layout. Collector traversal updates each snapshot’s reference slots in place and preserves its recorded bytes and schema. Metadata
restoration maintains the Outer index and direct package export registration.
The [transaction contract](Transactions.md) covers lifecycle changes, occupied
historical names, package dirty checkpoints and replay faults.

Focused-to-object promotion supplies earlier member values as detached save
overrides; it never edits the live object to manufacture a before snapshot.
`RestorePropertyValuePayload(..., true)` explicitly overlays a saved projection
onto initialized parent storage when omitted fields must survive promotion.
Ordinary snapshot callers keep the default complete baseline. Transaction parent
baselines preserve matching Array elements and Map values before loading selected
Struct fields. Transaction capture rejects container shapes that cannot restore
the selected fields while preserving omitted values. Checking whether to
preserve parent elements must not consume a Struct baseline marker. Package
readers consume that marker only at the corresponding Struct boundary.

Property snapshot capture/restore APIs return `std::expected<void, FPropertySnapshotError>`, with
owned validation context, operation and array indices, exact reference-table
failure reasons/counts, and Archive code/path context. The Archive retains its first local failure. Snapshot and copy boundaries
retain its owned typed value cause when available; opaque archive text is copied
only when there is no typed cause. `ToString` formats these operation-specific
causes at presentation boundaries. The legacy Archive string adapter remains
available to consumers requiring text. Shared property error records live in
`DObject/PropertyDiagnostic.h`.

Capture publishes its payload only on success. `RestorePropertyValue` and
`RestorePropertyValuePayload` validate the target and snapshot type before
decoding into the supplied storage. Unresolved hard references fail restoration.
Even a complete decode can fail the final trailing-byte check after writing
the target. A caller that needs the old value must isolate the read or provide
its own recovery.

`InitializeObjectFromDefaults` and `CopyEditableObjectProperties` return
`std::expected<void, FObjectPropertyCopyError>`, without string error outputs. They retain owned
source/destination types and identities, nested reference routes, and typed
property-value, snapshot, container and Archive causes. The caller owns graph
rollback for default initialization. Editable copy saves each destination
value before writing it. On failure it attempts to restore affected values
in reverse order, including a value whose read failed. The original error
retains the first recovery failure in `RollbackCause`. In that case the
destination may be partially restored. Only successful copying marks the
destination dirty.

Property snapshots and editable copies operate on selected values rather than
pretending to serialize a complete object; snapshots root their captured hard
references and remain process-local and unversioned.

Engine package field application formats the first Archive failure and any value
cause into an owned load diagnostic before candidate cleanup. The diagnostic
includes object and field identity and preserves the original Archive message;
it does not retain a resolver operation or require a recursive result hierarchy.

## Related Documentation

- [Package persistence](PackagePersistence.md): reflected capture, save operations and staged commit.

- [Reflection system](ReflectionSystem.md)
- [Asset Packages](../Assets/Packages/AssetPackages.md)
- [Asset Data Lifecycle and Storage](../Assets/Packages/AssetDataLifecycle.md)

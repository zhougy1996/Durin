# Serialization

Summary: Define canonical byte archives, object-aware logical serialization, duplication, default-relative tagged exports, and authored override intent.

Modules: Core, CoreDObject

Last reviewed: 2026-12-27

## Archive And Object Serialization

Core owns the generic byte Archive in `Serialization/Archive.h`. It provides
canonical little-endian primitives, raw transfer, bounded span regions,
position/remaining-byte queries, sticky structured failures, format/custom
versions, counting and hashing Archives, and bounded string, buffer, sequence,
alignment and zero-padding helpers. Persistent serializers use
`FCanonicalMemoryWriter`/`FCanonicalMemoryReader`; they never persist native
object representation, pointers, container capacity, ABI padding or unordered
iteration. `FArchiveState` independently carries direction, persistence, Cook,
editor-only filtering, bulk policy, purpose and target facts.

`Serialization/BinaryFormat.h` is the small convenience surface for explicit
binary families and reuses the same Archive byte substrate. Its typed integer
operations cover every non-boolean integral width and explicitly select little-
or big-endian encoding; named scalar helpers remain canonical little-endian.
Sequential readers and writers expose `Tell()`, bounded byte regions, canonical
unsigned VarInt plus ZigZag signed VarInt, and fixed GUID and XXH3-128 layouts.
VarInt readers reject overflow, truncation, and non-shortest encodings without
publishing a partial value. Configurable cursor limits bound the complete input
or output and each variable-width field; rejected writer operations append no
partial bytes.

`Serialization/BinaryEncoding.h` supplies allocation-free fixed-width integer
encoding shared by binary writers and `Hash/CanonicalHash.h`. Canonical hash
updates encode integers little-endian, booleans as one byte, enums at their
underlying width, and XXH3-128 low word before high word. String fields use a
uint64 byte length followed by exact bytes; this is distinct from Archive string
encoding. Callers choose fixed-width field types, ordering, domain/version tags
and any float normalization. These helpers do not introduce a build schema or
hash arbitrary object representations.

One `FBinaryWriter` retains one canonical Archive bound to its owned byte vector
for its complete lifetime; scalar calls do not reconstruct Archive state. The
writer is neither copied nor moved, and `TakeBytes()` starts a new independent
sequence without invalidating later writes. Its
floating-point operations preserve exact IEEE-754 bits, including signed zero;
format-specific equivalence such as normalizing `-0.0` before a compatibility
hash remains the responsibility of the owning format. Bounded sequential
regions and random-access integer reads validate their complete source range
before publishing output. DAST, Cook state, and package BulkData reuse this byte
cursor but continue to own their schemas, semantic validation, diagnostics, and
publication policy.

DAST uses its own [package file summary](../Assets/Packages/AssetPackages.md#file-summary-and-tables).
The raw companion segment is bound by the package summary and BulkData
descriptors. Embedded family payloads and raw DDC values use their owning codecs.

### Compact Binary

`Serialization/CompactBinary.h` owns Durin's bounded structured-value format.
It is local and makes no Unreal Compact Binary wire- or source-compatibility
claim. A field encodes a type byte, little-endian uint32 name length,
little-endian uint64 payload length, then exact name and payload bytes. The
supported kinds are null, bool, signed/unsigned 64-bit integer, finite 32/64-bit
float, UTF-8 string, binary, 12-byte object ID, array, and object. Arrays
preserve insertion order and forbid names; objects require unique names and
encode them in ascending byte order.

`FCbField`, `FCbObject`, and `FCbArray` own shared immutable bytes. Their views,
including nested binary views, retain that storage. Loading validates the whole
region before publishing a view. `FCbLimits` bounds encoded bytes, depth, field
count, strings, and binary payloads. Malformed, trailing, duplicate,
non-canonical, invalid UTF-8, non-finite, or over-limit values are rejected.
`FCbWriter` is the sole construction surface and freezes on save.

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
BulkData, reflected-Struct, or package-loading contracts.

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

CoreDObject layers `FObjectArchive` over that byte substrate. It owns reflected
logical descriptors, object/field/container scopes, hard and soft object
references and object-aware adapters. `DObject/Archive.h` forwards the Core
Archive API and temporarily aliases its prior memory-Archive spellings to the
object-aware canonical implementations for named migration consumers; it does
not contain a second primitive serializer.

`FArchive::Preload(DObject*)` is a void virtual extension point, with no work in
the base byte/save archive. Core only forward-declares the object type and owns
no loading implementation. Engine's package archive routes explicit serializer
requests through the object's temporary loader/export binding; see
[object preload](../Assets/Packages/ObjectLoading.md#object-preload) for ownership,
routing, cycle semantics and publication boundaries.

Core writes primitive and text values through canonical byte serialization.
The package archive interprets these bytes using the active field descriptor.
Structured readers can consume typed values through `TryLoadLogicalPrimitive`
and `TryLoadLogicalText`. A handled read reports malformed data directly.
Byte archives decode canonical bytes. Bounded text reads carry their allocation limit through
the logical hook. Object, field and container dispatch remains in `FObjectArchive`.

CoreDObject also owns the format-neutral construct-free package-linker
vocabulary in `DObject/PackageLinker.h`: checked null/import/export indices,
recursive serialized types, detached logical values, property tags, custom
versions, import/export records, and bounded table/path lookup. These records
contain no `DObject`, `FProperty`, AssetRegistry, Engine, or DAST-version
identity. Format adapters publish a complete `FLinkerTables` only after
validating table indices and Outer topology.

`DObject/CanonicalMapKey.h` is the sole low-level encoder for canonical Map-key
type tags, sortable signed and unsigned integers, zero-normalized IEEE floating
values, strings, names, GUIDs, enum storage, and Struct field framing. Both the
live reflected-property entry and construct-free decoded values use this
writer. Canonical traversal borrows key and value addresses for one pass.
The ordered key set owns a contiguous token buffer and records each token's
offset, length and original visitation index. Sorting compares unsigned bytes.
A failed token build leaves the caller's prior output unchanged. The live reflected APIs return
`std::expected<void, FReflectedMapKeyError>`, with typed failure reasons, owned property identities,
array bounds, and an outer-to-inner property/index route. The detached package
API returns `std::expected<void, FCanonicalMapKeyError>`. Neither API accepts diagnostic string
outputs; Archive, snapshot, and Engine adapters format at their result boundaries.

`DObject/PackageFormat.h` owns construct-free DAST freezing, writing, and bounded
reading. It consumes detached `FLinkerTables` without constructing `DObject` or
depending on AssetRegistry/Engine. BulkData placement is explicit detached input.
Canonical values, freeze validation, front-matter reads, complete closure reads,
and failure publication follow
[Asset package linker tables](../Assets/Packages/AssetPackages.md#linker-tables-and-canonical-values).
`WritePackage(...)` returns detached main and raw external-bulk buffers and
replaces neither caller output on failure.

### Object state and field selection

`DObject::Serialize(FArchive&)` is the one complete-object state-transfer entry.
Its base implementation calls `SerializeDObjectProperties(...)`, which enters
stable reflected-field scopes and walks supported save-selected properties.
A derived override calls its superclass implementation exactly once and may add
native state only through explicitly named `FArchiveFieldDescriptor` scopes and
semantic value operations. Missing or duplicate base calls, nested object entry
and unbalanced scopes fail deterministically. Except for Duplicate, structured
archives reject a repeated declaring type and field name within the same
open record, even if the logical type changes. Closing the record releases
its sibling identities. Reopening a container selector starts a new record
where the archive permits it. Package capture and loading both require
ascending container indices and each Map key before its value. Duplicate keeps
the active property chain for diagnostics and replays values in order.
Matching order and meaning are the serializer's responsibility. Exact byte
consumption cannot detect a same-size substitution.

The active chain identifies fields by declaring type and name. Container
segments retain their selectors. Full schema lives outside the chain.
During `OnEnterField`, `FArchiveFieldView` borrows either the reflected
`FProperty` or the explicit native descriptor. Consumers that need an owned
schema call `MakeDescriptor()` during that callback. The view and its
bindings must not be retained by path readers. Duplicate needs neither
recursive logical types nor a separate schema cache.

Object and reflected Struct walks share field selection and fixed-array
iteration. Duplicate saves the live value. Other writers resolve element zero
once before field entry so an omitted field opens no scope. Later elements
may supply replacements but cannot omit part of a fixed array.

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
CookedPackage, CookedPayload, or BulkData. Capabilities describe structured
fields, bounded raw payloads, canonical Map order, hard and soft references,
unknown-field retention, remaining-byte and position queries, custom versions,
and multi-pass discovery. Consumers branch on capabilities and Archive context
rather than implementation type. Discovery is save-like and may call a
serializer once before emission; a serializer must therefore expose the same
fields, logical types, versions, and references in both passes and must not
mutate persistent state.

`DObject::Serialize` remains the ordinary authored/object-state entry.
`DObject::SerializeCooked` is the materially different target projection entry;
its default delegates to `Serialize` for compatibility. A cooked package
Archive selects `SerializeCooked` during package harvest, export writing
and cooked load, and supplies persistent/Cook/editor-filter and
explicit target facts in every pass. Overrides call the appropriate base entry
once, serialize a detached or stack-local PlatformData projection, and do not
mutate the live graph, package dirty state, build state, diagnostics, or
residency. Cooked native fields absent from reflection are admitted only as
provisional compatibility candidates; the exact cooked Archive manifest and
complete field consumption validate them before publication. Cooked loads do
not restore authored-override intent.

Package loading accepts named fields in serializer order. Export and nested
Struct tags are unique and sorted by declaring type and field name. After
resolving legacy names, the loader restores that order only where needed
and rejects collisions before creating objects. The archive checks the first
unread tag, then uses binary search for a later key. Only a successful
out-of-order read needs a bitmap. Missing fields leave the cursor unchanged.
Unread tags must resolve to removed fields in authored packages. Cooked
packages require every tag to be consumed.

Each package load shares reflected bindings across schema validation,
dependency traversal, object serialization and override restoration. A binding
uses the normalized declaring type, stored field name and interned property
type. The same name can select a current property in one array element and
a historical conversion in another. The loader compares type parameters
directly, including nested Array and Map types. Native fields still supply
their descriptors on each call. Native Array and Map parameters must match
stored Struct versions even for empty containers. Text signatures serve
schema inspection and catalog output only.

`FArchiveLogicalTypeDescriptor` describes fixed-width scalars, enums, String,
Name, Guid, bytes, hard and soft objects, structs, Array, Map, and fixed arrays
without using C++ layout. There is no generic `sizeof(T)` serialization
fallback. `FArchiveFieldDescriptor` combines that recursive logical type with
the stable declaring type, field name, array dimension, and property flags;
offsets, padding, addresses, registration order, and RTTI are not persistent
identities. Raw bytes require explicit Archive support and, for a structured
authored Archive, an active field with a byte logical type.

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
a stable path. A consumer owns construction, publication, rollback, and
destruction; those lifecycle steps are never hidden inside `Serialize`.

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

`FSavePackageContext::Capture` prepares class defaults for selected relative
exports. `FPackageDefaults` follows Outer pre-order and keeps a stack of
`FDefaultObjectGraphMap` instances. Each dynamic root starts a correspondence.
A sibling resumes its enclosing graph. Object and weak references can therefore
match their paired template objects even when the pointers differ.

`SerializeReflectedFields` asks the package archive to resolve each property
before opening a field. Save filters and substitutions take precedence.
The archive reads the object's immutable override set and compares eligible
values directly against the current default container. Whole fixed arrays
share one omission decision. Persistent identity uses the property comparison
implementation with exact name spelling, serialized soft paths, bitwise
numeric identity and canonical Map key equality. For equal-size Maps,
direct integer and string keys can use native lookup when the adapter
advertises `EMapOpsFlags::CanonicalLookup`. The default Map then serves as
the index. Other keys use canonical tokens, including zero normalization for
floating-point keys. Editor identity keeps its own name and lookup semantics
and reports canonical key paths.

Ordinary Structs pass the corresponding default address to their children.
An empty parent patch is discarded unless required. A registered `Identical`
operation controls omission of its Struct. Required or overridden descendants
keep the enclosing patch even when identity would otherwise suppress it.
Native named fields have no reflected default container and remain complete.
The writer reads defaults in place and writes selected values directly to
the detached linker.

A reflected Blob is one atomic logical `Bytes` node regardless of byte count.
Equality is size plus exact byte equality and a changed or forced Blob emits as
one complete field. It has no indexed authored-override paths. Archive
field-count limits count the field once. Package-size and
allocation byte limits remain independent and authoritative.

A reflected authored-bulk value is a distinct atomic logical `BulkData` node.
Property identity compares logical size and verified content identity, never domain
schema, physical placement, or authority state. Multi-megabyte values still
contribute one Delta decision. Complete exports copy the payload directly.

DAST v19 preserves field ownership from the Archive declaration. Engine captures
the ordinary object-aware Archive graph into detached `FLinkerTables`, and
CoreDObject emits the canonical tagged-value sections from that model. Each
logical BulkData field becomes one linker value with explicit inline/external
placement; capture never writes offsets, handles, flags, or residency back into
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
replace their membership and ordering. Their reflected Struct elements compare
with the authoritative registered type default, never with a class-default
container element by index or key. Map keys retain complete canonical encoding.
The active element borrows its registered default during serialization.
Forced replacements also emit complete descendant values.
Dynamic owned roots establish their own class-default correspondence.
`AlwaysSerialize` reflected fields bypass default omission and emit a complete
value with ordinary provenance; required wire version sentinels use this flag.
It does not allocate an authored-override ledger. Required descendants also
keep their enclosing values present. Signed enum capture retains the underlying
signedness, so negative and positive enum changes participate in delta comparison.

DAST v19 carries an export baseline byte and a baseline byte before each Struct
value. Mode 0 is complete and uses constructor-initialized temporary storage;
mode 1 patches the initialized parent value; mode 2 copies the registered Struct
type default into managed temporary storage before applying present fields.
Complete saving emits all selected fields and skips the registered type default.
Type defaults can be nonzero and differ from the paired parent value.
Missing eligible defaults fail. Each present field retains its own name,
type, provenance and value. The reader validates tag identity, shape and
canonical order before object construction.

An omitted type-relative field follows later changes to the registered default.
Complete saving or a whole-container Forced replacement pins
all saved fields. Per-element override editing and stable element identity remain
deferred; ordinary omission creates no ledger marks. Hard-reference-bearing
fields of a type-relative Struct remain complete, including their descendants,
so dependency discovery and reference binding stay explicit. During binding the load archive
rejects an omitted direct hard reference under a Struct type default, including
through a chain of parent baselines. The detached v19 reader has no declaration
for an absent field.

Authored loading copies reflected defaults for delta exports from the paired
CDO/default subobject before applying saved fields. Both hard and weak references
to paired templates are remapped to loaded skeletons. A template weak reference
without an exported instance is cleared. An unmapped hard template reference
fails initialization. Native object fields are emitted completely because they lack a
reflected default-copy contract. An instance can emit a native field absent
from its CDO. Discovery and emission must still agree for each object.
Only reflected properties can carry authored replacement intent. Failure discards the unpublished graph. Cooked packages keep
complete values and do not require CDO initialization. This initialization
copies values only, never authored override state or PostLoad notifications.
A Struct with derived caches must invalidate them in PostDeserialize when
reflected fields change; FTextureSource detaches its decoded mip cache there.
Ordinary saving selects v19 delta mode; explicit complete exports skip default
initialization. Missing constructor-created default children reject delta saving.
Missing defaults, unsupported identity, graph or archive failures, schema
drift, duplicate fields and limit violations return a typed diagnostic.
Capture preserves any previously published linker on failure.

### Package harvest and export writing

`FSavePackageContext::Capture` selects Delta only for authored saves without
per-save substitutions or omissions. `EPackageSaveMode::Complete`, cooking and
nonempty save overrides bypass default pairing and comparison.
`HarvestPackage` freezes the selected objects, internal edges, hard imports,
versions, bulk descriptors and field schema. Cook repeats harvest after pruning
unreachable exports. Schema evidence records named fields with parent scope,
container counts and canonical Map tokens. Scalar array elements have no
individual harvest records. A save shares one declaration and lazily interned
linker type across occurrences of the same reflected property. Native fields
retain per-occurrence descriptors because the live serializer defines their
schema. Harvest retains the ordered key set for each reflected Map. The writer
verifies container counts before reserving output, borrows fresh entries and
checks each key against its harvested token using one scratch buffer. If
visitation order changed, the writer sorts the new keys and accepts only
the same canonical set. Neither pass shares live entry addresses with the
other. Native serializers that submit individual key tokens retain per-key
scope and byte checks.

Reflected Map overrides replace the entire container. Package capture
therefore keeps canonical tokens in the ordered key set and omits per-entry
key notifications. On little-endian hosts direct integer and floating-point
keys paired with direct numeric values use the packed row layout. Harvest
checks token uniqueness once. Export copies each verified key and value
in canonical order. Both passes account for the logical key and value slots
and check the depth limit without entering individual property scopes.
Other Map shapes retain scoped traversal for nested fields, references and
diagnostics. Snapshots and transactions retain the ordinary visitor path.

Harvest propagates required, reference and bulk
flags to enclosing fields. Identical reflected values can advance past their
schema without serializing again. Omitted fields containing hard or weak
references or bulk still verify dependency and storage evidence without
writing payloads.

`WriteExports` builds canonical indices before invoking the same live serializer.
Harvest checks sibling field uniqueness once per record. Export reuses the
ordered harvest declarations and parent scopes to detect unexpected or
repeated fields without building a second name index. Each field writes
straight into the detached linker. The archive checks scope
order, descriptors, positional elements, Map tokens, references and bulk
metadata against harvest. Malformed shapes, unsupported reflected custom
Structs, limit violations and drift fail before publication. Complete Struct
values have a Complete baseline. Only existing reflected replacement boundaries
carry Forced provenance in authored packages. Cook ignores authored intent.

### Authored Override Intent

The immutable `FOverriddenPropertySet`, `FOverridableManager` facade, durable
replacement semantics and restricted load restoration are defined in
[Authored Property Overrides](PropertyOverrides.md). Ordinary Explicit values,
Forced complete-field intent and Complete emission remain distinct.

### Struct Serialization and PostDeserialize

Structs use the shared reflected save-selected field walk by default. A declared
`FDStructOps::Serialize(FArchive&, void*)` callback replaces that complete walk
for every Archive purpose and is invoked exactly once per value. Loading decodes into managed storage initialized according to the explicit
Struct baseline described above. After the complete field walk
or custom serializer succeeds, an optional `PostDeserialize` callback receives
the Archive purpose and source format version and returns `std::expected<void, FObjectValidationError>`.
The context has no error-text slot or text rejection helper. `FDStructOps` version 2
requires this typed callback signature. Failures retain the Struct identity,
source version and module-owned cause through Archive/snapshot results. Only successful repair is
copy-assigned into the live destination, so truncation, missing capabilities,
or `PostDeserializeRejected` leaves the prior value unchanged. Hidden GC
references remain the separate responsibility of `CollectReferences`. A custom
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
Struct fields, so excluded fields are not accidentally reset by detached storage.
Transaction object capture rejects arrays without reversible load operations or
CopyAssign and maps without reversible load operations or Lookup. This prevents
capturing a state whose detached restore would silently reset omitted fields.
Container overlay uses the non-consuming `PreservesContainerParentValues` query;
`GetStructBaseline` is called only at a Struct boundary because package readers
consume a baseline marker there.

Property snapshot capture/restore APIs return `std::expected<void, FPropertySnapshotError>`, with
owned validation context, operation and array indices, exact reference-table
failure reasons/counts, and Archive code/path context. The Archive retains its first local failure. Snapshot and copy boundaries
retain its owned typed value cause when available; opaque archive text is copied
only when there is no typed cause. `ToString` formats these operation-specific
causes at presentation boundaries. The legacy Archive string adapter remains
available to consumers requiring text. Capture
publishes its payload only on success; restore retains the existing detached
Struct/container commit and hard-reference resolution rules. Shared property
error records live in `DObject/PropertyDiagnostic.h`.

`InitializeObjectFromDefaults` and `CopyEditableObjectProperties` return
`std::expected<void, FObjectPropertyCopyError>`, without string error outputs. They retain owned
source/destination types and identities, nested reference routes, and typed
property-value, snapshot, container and Archive causes. Default initialization
still delegates graph rollback to its caller. Editable copying restores earlier
fields on failure, retains the original failure plus the first rollback failure,
and marks the destination dirty only on success. The first rollback failure
remains a separate optional snapshot outcome. Engine/editor callers
format explicitly with `ToString`.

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

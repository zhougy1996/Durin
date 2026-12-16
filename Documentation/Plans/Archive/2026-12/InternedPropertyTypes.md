# Interned Property Types and Tagged Packages Plan

Summary: Share immutable property type names in CoreDObject and migrate DAST v13 packages to self-describing v14 tags without package schemas.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

All stages through 10D are complete. Only tagged DAST v14 is supported.
The baseline uses Durin 8f0f4fcf9 and UE 5.8.
[Stages 9A and 9B](PackageSchemaTypes.md) removed duplicate
capture and nested value types. V13 still resolves sparse nested fields
through stored schemas.

A read-only count across 39 v13 packages found 1,164 top-level tags with 73
distinct root types and 1,027 package type entries with 183 distinct types
after resolving names and child references. These counts describe sharing
opportunities. Measure runtime costs separately.

On 2026-12-16 the Stage 9C changes over 8f0f4fcf9 passed the
Win64-Debug-DurinEditor all build and 145 tests across PackageLinkerContractTests
(24), PackageWriterContractTests (30), PackagePersistenceTests (42),
PackageRegistryContractTests (10) and AssetCookTests (39). This selection
covers the new API and the unchanged wire enum shared through PackageLinker.h.
The broad transitive test set includes unrelated editor and GPU consumers.
At that revision the codec still used FSerializedType. SHA-256 checks matched all
39 main files and eight sidecars against the Stage 0 baseline.

On 2026-12-16 the Stage 9D changes over 6e4ebd25b passed the
Win64-Debug-DurinEditor all build and 1,004 permanent tests in 15 targets.
The selection covers the changed test fixtures and package consumers across
the public linker ABI change. PackageLinkerContractTests, PackageWriterContractTests,
AssetPackageTests, PackagePersistenceTests, PackageRegistryContractTests,
AssetCookTests, CookFunctionalTests, MaterialPackageTests,
MaterialEditingPersistenceTests, MaterialCookTests, EditorAssetWorkflowTests,
PrimaryAssetTests, AssetMetadataQueryTests, TextureTests and StaticMeshTests
passed. DevTool asset checks found all 33 Sandbox and 15 RoadWeaver packages
compatible, including shared content. Neither audit recommended resaves.

On 2026-12-16 the Stage 10A changes over 5f74cb61f passed the
Win64-Debug-DurinEditor all build and 1,005 permanent tests in the same 15
targets. The new async test compares saved bytes with synchronous encoding
after editing and clearing nested containers immediately after submission.
The sparse writer test checks field identity, provenance, declaration order
and rejection of mismatched owners and types. The Stage 9D read-only corpus
check passed again in both orders with and without retained type tables.
All 39 main files and their Bulk sidecars matched the baseline hashes.
Sandbox (33 packages) and RoadWeaver (15 packages) passed the compatibility
audits without resave recommendations. No v14 changes or migration were made.

On 2026-12-16 the Stage 10B changes over c477f8e4f passed 477 tests on
Win64-Debug-DurinEditor. PackageWriterContractTests, PackageLinkerContractTests,
PackagePersistenceTests and PackageRegistryContractTests cover the codec,
capture and Registry. AssetPackageTests, AssetCookTests and CookFunctionalTests
exercise the unchanged live v13 policy. The public addition is a version
constant with no linker layout or ABI change. Sandbox (33 packages) and
RoadWeaver (15 packages) passed audits with no resave recommendations.

On 2026-12-16 the Stage 10C changes over 491e0a5ac passed the
Win64-Debug-DurinEditor all build for the public linker layout and capture
API changes. Consumer coverage included PackageWriterContractTests,
PackageLinkerContractTests, PackagePersistenceTests, the asset-package
domain, AssetCookTests, CookFunctionalTests, MaterialPackageTests,
MaterialCookTests, MaterialEditingPersistenceTests, EditorAssetWorkflowTests,
TextureTests, StaticMeshTests, CookedMeshLoadingTests and AssetMetadataQueryTests.
These 19 targets passed 1,056 tests. The additional capture consumer
LevelMutationTests needs the shared authored-shaders environment because
its forward-reference duplication test creates a material. With that
environment enabled, all 83 cases passed in isolation and together
(1,139 distinct tests across 20 targets).

All 39 tracked v13 packages encoded in memory to the same v14 main file
hashes as Stage 10B (524,611 bytes total), with byte-identical Bulk payloads.
Source and sidecar hashes remain unchanged. The project audits found 33
compatible packages in Sandbox and 15 in RoadWeaver with no recommended
resaves. Stage 10D owns the on-disk migration and v13 reader removal.

On 2026-12-16 Stage 10D used 28103b8e2 as the recoverable source revision.
All 39 main files and their sidecars matched the pinned baseline before
conversion. A temporary detached conversion wrote to a separate directory.
After projecting Struct types to named identities and ignoring the rebuilt
name pool and wire version, the complete linker tables compared equal,
including imports, exports, values, object flags, baselines, provenance and
custom versions. Writer metadata matched front-matter reads. A second v14
write was byte-identical for every package. The converter was removed.

The detached v14 output totaled 524,611 main bytes (previously 560,877).
Explicit live resaves of the 36 authored packages normalized four meshes
(Box, Sphere, SplineBox and GrayboxPawn) to the declared signed int8
EStaticMeshImportAxis backing type. GPUInstanceCulling64 and GrayboxStage15
gained missing path-derived ActorGuids via DLevel::FillMissingActorGuids.
The second live save matched the first byte for byte. The final corpus,
including the three cooked texture fixtures, totals 524,925 main bytes.
All eight sidecars (8,135,491 bytes) match their original SHA-256 hashes.
Independent Registry decoding matched the baseline asset identities,
bundles, dependency lists (25 hard and one soft), counts and Bulk hashes.
The registry reader policy fingerprint advanced to 0x41504313. Only the v14
codec remains. The load archive no longer reinterprets unsigned enum data
as a signed value. The canonical resave host starts ShaderBuild before
loading authored materials. The Game build includes TaskScheduler directly
in EngineLoop for task initialization and shutdown. Earlier stage descriptions below are historical.

The Win64-Debug-DurinEditor all build and Win64-Debug-DurinGame
SandboxGameReceipt and RoadWeaverGameReceipt builds passed. Explicit
resaves of Sandbox, RoadWeaver, Engine and Water matched the normalized
snapshot again with the final reader. Non-incremental Win64 Game Cook
published 10 Sandbox and 32 RoadWeaver packages with zero hits or failures.
All 42 output preambles identify v14. Final compatibility audits passed
for Sandbox (33) and RoadWeaver (15) with no recommended resaves.
On Win64-Debug-DurinEditor 1,110 tests passed across the 19 package and
consumer targets listed for 10C plus EditorShellTests. The old expanded
Struct fixture was removed. Enum coverage uses signed and unsigned tags
at all four widths.

## Goal

Keep the historical type on each tag through a small immutable handle. Use
one tagged representation for editor and cooked packages. Preserve detached
async snapshots, baseline and override semantics, historical inspection and
deterministic bytes. Keep shared save and Registry completion paths unchanged.

## Design decisions

- Follow UE 5.8 CoreUObject `Public/UObject/PropertyTypeName.h` and
  `Private/UObject/PropertyTypeName.cpp` for process-wide interning. One
  CoreDObject implementation owns the table across modules. A 32-bit handle
  reserves zero for empty. Intern by complete structural identity, compare
  full keys on hash collisions and publish one immutable entry per key under
  concurrent insertion. Keep storage stable for the process lifetime.
  Start with simple synchronization. Avoid per-package caches and eviction.
- Follow `Private/UObject/PropertyTag.cpp` and
  `UStruct::SerializeVersionedTaggedProperties` in `Private/UObject/Class.cpp`.
  Preserve the declaring owner where Durin needs it for inherited fields.
  Store name, type, provenance and value on each authored field. Containers
  carry parameter types. Struct identity includes applicable version information.
  Members carry their own tags, including sparse overrides. Empty containers
  still provide element types. Keep original identities for diagnostics and
  derive new handles for redirects without mutating shared entries.
- V14 writes the type description with the tag using package-local names and
  ordered parameters. Remove the standalone Types and Schemas sections.
  Keep process indices out of bytes, persistent hashes and canonical ordering.
  Measure repeated type bytes against v13 before finalizing the layout.
  Retain deterministic Values traversal for external Bulk layout.
- Keep the existing name comparison semantics. Durin's default `FName`
  comparison ignores case while v13 qualified names compare bytewise. Preserve
  exact stored spelling and identity across interning and redirects.

## Unversioned serialization decision

Defer both an unversioned Cook format and `FUnversionedStructSchema`.
UE 5.8 `UStruct::SerializeTaggedProperties` selects a separate unversioned
path. In `Private/Serialization/UnversionedPropertySerialization.cpp`,
`FUnversionedHeader` describes which positions have values.
`FUnversionedSchemaRange` can walk the reflected property chain directly or
use the optional `CACHE_UNVERSIONED_PROPERTY_SCHEMA` serializer cache built
from a UStruct and editor-only filtering policy. That cache cannot reconstruct
historical field identities from a package.

Durin's `AssetPackageTaggedCodec.cpp` reads a linker before applying cooked
target options. `AssetPackageLinkerLoader.cpp` applies cooked filtering and
dependency rules. Keep these distinctions within the shared tagged path.
Revisit a separate cooked format only if profiling shows material tag costs
and Cook and runtime can guarantee identical field order, filtering and
version compatibility. Assess caching separately if reflected traversal then
proves costly. No new mode flag, schema cache or invalidation API in this plan.

## Stage 0 findings

### Identity and migration

- Reflection and native serializers produce `FArchiveLogicalTypeDescriptor`
  in Archive. Keep its scalar and container construction API for archive
  callers. At the existing `AdaptLinkerType` boundary in PackageCapture,
  intern bottom-up once per captured field description, including the
  reflected Bool correction. Pass the resulting handle through tags.
  Leave offsets, owners, field names, default comparisons, override paths,
  filtering, object references and serializer callbacks outside the pool.
  Weak references remain unsupported by ordinary capture.
- Preserve the exact recorded enum backing kind. Capture currently selects
  unsigned storage by width. Keep that mapping for v13 and use declared
  signedness for new v14 captures. Never infer a historical sign from current
  reflection. Preserve fixed dimensions, reference target spelling and
  intrinsic codes. NativeFieldVersion participates in archive comparisons
  but v13 capture drops it. Carry explicit native Struct versions in the
  v14 parameter, treating zero as unspecified for legacy data. Require an
  explicit conversion for incompatible versioned native layouts.
- Keep the v13 reader's type, count, baseline and field membership checks
  until projection. Map sparse children by stored name. Preserve Complete
  as a baseline with no inheritance. V14 can check shape, unique names,
  provenance and value types without reflection. It cannot prove a field
  never recorded by the producer was missing. Check required fields during
  binding when the matching layout is known. Allow added fields to retain
  defaults under existing compatibility rules.
- Use one signature formatter for inspection and load in 9D. Preserve the
  current fixed-array element projection, enum width, reference defaults,
  intrinsic names and ordered container signatures used in
  AssetPackageLinkerSchema and AssetPackageTaggedCodec. Compare against
  reflected signatures after alias resolution. Keep raw tags for inspection,
  dependency scans and reference rewriting without constructing a class.
  Missing classes remain inspectable and block live resave. Keep removed
  tags during offline conversion and use existing discard and deprecated
  routes on live load. Block conversion on unresolved semantic loss.
- V13 capture emits zero AuthoredFlags. Only a writer fixture explicitly
  assigns a nonzero value. Preserve all bits in 9D and reject nonzero flags
  during v14 migration pending an explicit mapping. No tracked asset uses them.

### Baseline

The three Durin.dworkspace roots yielded 134 matching source and test files
including CoreDObject, Engine, AssetMaintenance, DurinAssetTool check/resave,
editor tools and native fixtures. Search for archive descriptors, serialized
types, tags, linker tables, DAST, authored flags and .dasset references.
The inventory is in `Build/InternedTypes-8f0f4fcf9/consumers`. The workspace
DevTool asset audit also has Python fixtures for paths and opaque file bytes.

At 8f0f4fcf9 enumerate tracked .dasset and .dbulk files with LFS hydrated.
Sort by repository path, hash bytes with SHA-256 and decode the Names,
Registry and Schemas sections per PackageReader. The local baseline folder
contains paths, inspect.py and baseline.json with per-file sizes, hashes,
asset paths, classes, redirects, primary IDs, bundles, dependency lists,
searchable names, external Bulk hashes and nonzero flags. Refresh into a
separate location for later comparisons.

Engine has 22 packages including three TextureCookedBaseState fixtures,
Sandbox 14 and RoadWeaver 3. The 39 packages total 560,877 bytes and eight
sidecars total 8,135,491 bytes. Registry totals are 39 assets, 25 hard,
one soft and zero build references.

On Win64-Debug-DurinEditor at 8f0f4fcf9 the baseline passed
PackageWriterContractTests (30, including SparseStructResolvesNamesByStoredField),
PackagePersistenceTests (42, including AsyncSaveRetriesAfterConflictAndMatchesSynchronousBytes)
and AssetCookTests (39). These are behavior checks. The file inventory covers
tracked packages only.

## Stage 9C comparison with UE 5.8

The CoreDObject table uses the same 13-bit block index and 13-bit offset as
UE's `FPropertyTypeNameTable`. Both reserve zero, use a shared read lock for
intern lookup, verify structural identity on hash matches, publish stable
blocks and resolve known handles without the lookup lock. Parameter access
returns an empty handle outside the valid range.

| Area | UE 5.8 | Durin decision |
|---|---|---|
| Node representation | Flat preorder sequence of FName and InnerCount | One record per unique type with EValueKind, exact UTF-8 qualifier, numeric metadata and up to two interned children. This preserves DAST case distinctions and shares subtypes. |
| Parameters | Type names can encode paths and arbitrary parameter lists | GetParameter indexes ordered container children. GetNumericParameter carries enum storage, dimensions, intrinsic codes or a native version. The current domain needs at most two children. |
| Publication | Atomic range reservation and separate block allocation lock | A single write lock covers the second lookup, index assignment and allocation. Each insert occupies one slot. |
| Equality | Index fast path and structural fallback for embedded parameter offsets | Every child has its own canonical index. The write-side recheck allows index-only equality. Internal hash keys stay process-local. |
| Construction and failure | Builder, reflection and archive entrypoints with fatal storage limits | TryIntern accepts validated child handles and returns empty for invalid shapes, depth, expanded size or capacity. The 32-bit index is unsigned. |
| Integration | FProperty saves type names and the archive serializes nodes | 9C adds the pool only. 9D handles v13 adaptation. 10B owns current wire descriptions. No ordering by process-local index. |

## Stage 9D comparison with UE 5.8

Like UE's `FPropertyTag::SetType` and `ApplyRedirectsToPropertyType`, a tag
holds a small immutable type identity and redirects rebind a handle. A shared
formatter computes signatures for inspection and binding. There is no owning
`FSerializedType` tree or pointer lookup into one. See
[Package Persistence](../../../Runtime/ObjectSystem/PackagePersistence.md#property-type-identity).

| Area | UE 5.8 | Durin v13 |
|---|---|---|
| Capture | FProperty builds a type name for its tag | AdaptLinkerType consumes archive descriptors and preserves detached async snapshots. Enum storage stays unsigned by width. Native Struct versions remain outside v13. |
| Struct members | Named Struct identity with tagged members | TryInternV13 retains the ordered expanded member handles required by v13 signatures on disk, complete values and canonical map keys. The regular entrypoint still rejects Struct children. |
| Wire identity | PropertyTag.cpp serializes Tag.TypeName | The existing Types and Schemas sections and per-field IDs remain. The writer orders distinct types structurally and assigns local IDs independently of pool insertion order. |
| Redirects | Resolve a replacement type before property conversion | Apply immutable substitutions to linker types, tags and schema fields and retain identity evidence. The inspection catalog uses the same traversal without live objects. |
| Validation | Type names can represent incomplete historical information | Validate the v13 graph and child shape, then intern in dependency order. A later ordering or package error can leave valid nodes resident. Empty handles are rejected on write. |

The read-only v13 check ran in two fresh PackageWriterContractTests processes
with forward and reverse package order. For each of the 39 packages, ReadPackage
followed by WritePackage reproduced both main and Bulk bytes with the decoded
type table and again after clearing it. The temporary corpus harness is retained
locally as `Build/InternedTypes-8f0f4fcf9/Stage9DRoundTrip.inc`. The permanent
tests cover reverse structural ordering and shared-linker redirect isolation.

## Stage 10A comparison with UE 5.8

In CoreUObject, `FStructProperty::SerializeItem` delegates to the Struct.
When it uses versioned tagged serialization, `UStruct::SerializeVersionedTaggedProperties`
uses a property tag at each level. Durin now shares the same tag representation
and field capture logic across exports and Struct members. Arrays and maps
still describe their elements through container parameters.

- UE serializes through an archive and can select native or binary Struct
  serialization. Durin retains a detached tree for asynchronous writes,
  including declaring owners, override provenance and delta baselines.
- The v13 writer projects named Struct types to expanded wire types in
  declaration order. The reader retains these types, resolves each stored
  field by name and derives the nested owner from the enclosing Struct.
  The Types and Schemas sections and field IDs remain until the v14 cutover.

## Stage 10B comparison with UE 5.8

UE 5.8 CoreUObject `Private/UObject/PropertyTag.cpp` writes `Tag.TypeName`.
`Private/UObject/PropertyTypeName.cpp` serializes a preorder sequence of
names and child counts. V14 follows that traversal and interns on read.
Both exports and nested Structs use the same tag layout. See the
[current wire description](../../../Runtime/Assets/Packages/AssetPackages.md#tagged-package-codec).

- DAST packs a kind and arity in one byte. Only named types need package
  name indices. Numeric parameters retain native versions, enum storage,
  array dimensions and intrinsic codes. A process handle never reaches disk.
- Durin retains declaring owners, provenance, explicit baselines and detached
  async snapshots. It uses counted property sequences and a closed value
  domain. UE uses archive property serializers, tag sizes and terminators.
  There is no unversioned schema or native binary Struct path in this codec.
- DAST retains its own envelope, section digests, Registry, thumbnails and
  external Bulk layout. V14 custom versions precede exports in Values.
  The codec cannot infer omitted required fields from sparse tags.
  Binding, native layout compatibility and production version selection
  remain consumer work. Stage 10D owns the tracked asset migration.

### Stage 10B corpus results

Two fresh processes read the 39 baseline packages in opposite orders, wrote
each format in memory and compared the resulting per-file XXH3-128 hashes.
Both orders agreed. Each v13 output matched its original bytes. Decoding
and re-encoding each v14 output reproduced the main and Bulk bytes exactly.
The eight sidecars (8,135,491 bytes) were unchanged. Registry-only reads
matched the metadata returned by each write. Source SHA-256 hashes still
match the baseline. The temporary harness is local to the baseline folder.

| Measurement across the corpus | v13 | v14 |
|---|---:|---:|
| Main bytes | 560,877 | 524,611 |
| Names bytes | 76,256 | 56,370 |
| Types and Schemas bytes | 14,100 | 0 |
| Values bytes | 448,792 | 450,270 |
| Type IDs or inline descriptions in 4,549 tags (included in Values) | 4,549 | 7,892 |
| Encode ms per pass, forward / reverse | 348 / 346 | 293 / 307 |
| Decode ms per pass, forward / reverse | 164 / 169 | 145 / 151 |

Inline type descriptions cost 3,343 additional bytes. Removing the two
tables, their directory entries and unused names reduced main bytes by
6.47% overall. Times average three iterations per package after warm-up,
using already decoded linkers and resident buffers on the Debug preset.
They exclude capture and file I/O and are indicative only. Live v14 loading
and conversion checks against current reflection are still pending.

## Stage 10C comparison with UE 5.8

CoreUObject `Private/UObject/Class.cpp` resolves redirected property names
in `UStruct::SerializeVersionedTaggedProperties`, tries `ConvertFromType`
and applies the tag through `SerializeTaggedProperty`. Durin resolves the
stored name and type against current reflection without a saved field
descriptor, per-load schema bindings or a second set of type comparisons.

- Capture interns a type only when materializing a present tag. The v14
  writer derives names and Bulk layout from tags. Live saving, relocation,
  reference rewriting and Cook all emit v14. Capture has no version switch.
  This isolated migration needs no v13 writer or parallel binding path.
  The v13 reader keeps temporary type and schema tables private.
- Durin retains detached snapshots, explicit declaring owners and baselines,
  preconstruction dependency checks, forced override restoration and per-tag
  migration evidence. The inspection catalog is a worker-side snapshot of
  current reflection. It is independent of the removed wire schemas.
- UE supports property-specific conversion. Durin accepts compatible
  signatures and registered aliases or deprecated routes. A known mismatch
  still fails. The loader can discard removed fields. The load archive
  checks missing hard references against reflection under type defaults.
  The wire reader alone cannot infer absent fields.

## Implementation Stages

### Stage 0: Resolve type and migration boundaries

- [x] Trace `FArchiveLogicalTypeDescriptor`, reflected properties,
  `FSerializedType` and signatures through Capture, inspection and loading.
  Record which archive-only data must remain outside type identity. Decide
  where to construct the handle once without adding another descriptor tree.
- [x] Inventory all workspace source, tests, package tools and assets. Resolve
  nonzero `AuthoredFlags`, native versions, complete Struct validation,
  removed fields, missing classes and historical signature conversion before
  discarding schema data. Record a disposition for each, including unsupported
  migration cases. Preserve wire validation without requiring current reflection
  for read-only inspection.
- [x] Capture a reproducible v13 baseline with package and Bulk hashes, sizes,
  registry facts, dependencies and representative sparse, Cook and async cases.
  Refresh the inventory at migration time. Keep raw artifacts under Build.

### Stage 9C: Intern property type names in CoreDObject

- [x] After Stage 0, implement `FPropertyTypeName` and private storage. Reuse
  existing type kinds and preserve scalar width, signedness, enum backing,
  reference identity, fixed dimensions and ordered container parameters.
  Validate external descriptions and bound depth, node count and name sizes
  before publishing entries. Keep reflected object pointers out of the pool.
- [x] Verify equivalent independently constructed types share identity across
  threads. Exercise differing parameter order, case, versions, storage growth
  and invalid input. Check handle size and stable reads during insertion.

### Stage 9D: Replace owning type copies while keeping v13 readable and writable

- [x] After 9C, migrate capture, tag and schema fields, reader, writer,
  redirects and consumers to handles. Isolate v13 expanded Struct descriptions
  and local type IDs inside the compatibility path. Preserve the existing
  type ordering and disk type checks. Avoid duplicating archive conversions.
- [x] Require byte-identical v13 main and Bulk round trips on the baseline,
  including different intern insertion orders. Verify a redirect in one
  linker leaves another linker's original names and signatures intact.

### Stage 10A: Unify nested and top-level property tags

- [x] After 9D, use one field representation for object and Struct values.
  Emit tags during capture and project v13 fields by stored name during read.
  Keep any v13 reconstruction local to its codec until cutover. Remove
  parallel nested field arrays and Struct member expansion from the new path.
- [x] Verify inherited fields, omitted earlier fields, complete and delta
  baselines, forced overrides, empty containers and nested references.
  Check equivalent sync and async snapshots after source objects change.

### Stage 10B: Encode and decode DAST v14 tagged values

- [x] After 10A, implement v14 framing, section directory, hashes, registry
  offsets and canonical typed values. Remove SchemaId, FieldId and TypeId
  from v14 tags. Keep v13 available for migration until all consumers switch.
- [x] Test malformed type arity and depth, duplicate identities, bad indices,
  truncation, Bulk boundaries and deterministic output across processes.
  Compare size and encode/decode costs on the baseline. Verify Registry-only
  reads agree with metadata emitted during save without a save-time reread.

### Stage 10C: Bind stored tags directly across consumers

- [x] After 10B, switch loading, inspection, reference rewriting, dependency
  gathering, override recovery and Cook to tags. Resolve historical types
  against current reflection only where binding requires it. Preserve alias,
  deprecated, removed and incompatible field diagnostics.
- [x] Remove ordinary schema discovery, expansion, field ID lookup, schema
  binding and redundant tag equality tests. Keep migration-only code isolated.
  Validate material, texture, mesh, editor workflows and cooked runtime loads,
  including editor-only filtering and dependency closure.

### Stage 10D: Migrate assets and retire v13

- [x] After 10C, dry-run conversion to separate output using the pinned v13
  baseline. Compare logical values, identity evidence, registry facts,
  references, override provenance and Bulk payload hashes. Investigate every
  discrepancy before replacing assets. Keep a recoverable source revision.
- [x] Convert all tracked source packages and sidecars together, regenerate
  cooked outputs and update format-dependent cache versions. Verify both
  Sandbox and RoadWeaver, including shared content, with compatibility checks,
  load, resave and Cook. Require a byte-stable second v14 save.
- [x] Once inventory and consumer checks pass, remove the temporary converter,
  v13 branches and remaining schema-only fixtures. Retain behavioral tests.
  Update [Serialization](../../../Runtime/ObjectSystem/Serialization.md),
  [Package Persistence](../../../Runtime/ObjectSystem/PackagePersistence.md) and
  [Asset Packages](../../../Runtime/Assets/Packages/AssetPackages.md).

## Acceptance

Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
guidance throughout. Search all workspace consumers for shared API changes.
Use the all build for the public type and linker layout cutover because ABI
changes reach independent modules. Run affected native tests separately,
including writer, persistence, Registry, asset packages and Cook. Record
revision, preset, corpus, results and remaining gaps against final inputs.
Reuse unchanged coverage under the [test policy](../../../Agents/Testing.md#choose-execution).

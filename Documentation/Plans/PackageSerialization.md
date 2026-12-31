# Package Serialization Plan

Summary: Align Durin package loading and saving with UE 5.8 archive and linker responsibilities, including asset migration where needed.

Last reviewed: 2026-12-31

Status: Active
Completed:

## Current Status

**Stage 2 in progress.** [Core memory archives](#core-foundations-for-the-paired-linkers)
now share positioning and encoding. Both binary wrappers are removed.
Core now reconstructs exact names from plain UTF-8 bytes and internal numbers.
Stage 2 targets v21 only. All 58 tracked packages now use v21. The offline
migration used the v20 inputs at `f2a8d54d2` and the struct definitions shared
with the last v20 runtime at `9b193d1ca8`. The reader still accepts only v21.
Stage 3 records the conversion checks and remaining editor rehearsal.

- [x] Remove global Struct instances and their registration, comparison
  preflight and shutdown contracts. Class defaults still seed parent patches.
  Whole-container replacement now writes complete elements, so registration
  no longer has to construct values for package delta encoding.
  On `9b193d1ca8` plus this change, Win64-Debug-DurinEditor passed
  `build all` and `test CoreObjectTests CoreTransactionContractTests PackageWriterContractTests PackageLinkerContractTests AssetPackageTests MaterialEditorInteractionTests`.
  This covers generated v21 packages. Direct replay in the old v20 executable
  remains unverified.

Ordinary saves now assign final slots once after harvest. The validated
load image keeps export views and import uses. Restoration follows sized
tags directly. Next carry admitted import slots through binding and verify
private and shared loading, editing and relocation before comparing costs
with the [v19 baseline](#v19-baseline). Detached capture still serves Cook
and table consumers. It is outside ordinary save and byte output.

Stage 2 archive verification at `b56d7cb2c6` used
`windows-msvc-x64` and `Win64-Debug-DurinEditor`. `DevTool build all` passed.
`DevTool test all` passed all 143 ordinary native targets, including package,
cache, shader and Sandbox consumers. Core tests cover backpatching at the
total limit, explicit truncation, invalid seeks, 4096-byte padding, bounded
prefix writes and independent string and aggregate limits. Engine and Sandbox
source and test scans found no references to either retired binary class or
the former canonical memory classes.

Stage 2 name and UTF-8 verification on `b56d7cb2c6` plus this change used
the same Windows profile and preset. `DevTool build all` and all 143
ordinary native targets in `DevTool test all` passed. Core cases cover
literal and numbered suffixes, display case, invalid inputs before interning,
UTF-8 scalar boundaries and embedded NUL policy. The non-Windows wide
conversion branch was not exercised on this host.

### Stage 0 property and dependency decisions

UE 5.8 `Class.cpp` selects properties using archive policy, defaults and
overrides. `PackageHarvester.cpp` gathers per-export object references
and separately collects eligible soft paths. `SavePackage2.cpp` translates
object sets to indices in `BuildLinker`. Cook writes empty DependsMap rows
and builds preload prerequisites separately. Preserve these distinctions.

- Use the same property selection for harvest and writing. Prefer linked
  property order and sized tags for skippable fields. Allow native fields
  in serializer order. Remove v19 sorting and region assumptions from the
  new traversal. Validate bounds even when skipping. Keep deterministic
  Map keys and collision checks because Cook reuse fingerprints saved and
  bulk bytes. Sort live entries without copying values where possible.
- Keep whole-container replacement, inherited defaults and explicit Forced
  intent. Per-key Delta would change membership after default edits. Preserve
  inherited hard dependencies for catalog inspection without requiring an
  unused import. Collect soft paths from retained fields. Ordinary weak uses
  reuse exact targets known after harvest. Cook and shared roots require
  imports. Drop forward-use patch lists from the live path.
- In `Material.cpp`, cooked texture parameters transfer typed references
  from local copies. Restore and validate them before installing parameters.
  `MaterialCookedProgram.cpp` consumes prepared program bulk. Keep both
  visits inside preparation. Harvest can skip payload reads. Validate source
  bulk at save, including omitted values, and retain lazy ranges on load.
- Keep purpose, target, versions, filters and replacements stable. Actor
  PIE fields stay outside package saves. Authored material validation and
  native version declarations depend on archive context. Reject unharvested
  required identities before publication. Hand only owned output to file
  workers. Verify caller-supplied filter consistency during implementation.
- Keep detached values available for explicit capture, relocation and
  editing. Schema inspection and Cook source discovery need projections.
  Remove obligatory whole-package capture and replay from ordinary saves.
  Use the indexed load design below. Omit command kinds Durin never emits.

On `006c7c60d` with the Stage 0 test cleanup, `PackageWriterContractTests`
and `AssetPackageTests` passed on Windows MSVC x64, `Win64-Debug-DurinEditor`.
This validates the remaining checks against current production behavior.

### Stage 0 load findings

Source review of UE 5.8 CoreUObject and Durin `5da992a5c`. This comparison
establishes control flow. Performance and failure injection remain untested.

| Concern | UE 5.8 | Durin decision |
| --- | --- | --- |
| Blocking and async requests | `UObjectGlobals.cpp::LoadPackageInternal` issues an async request and flushes its ID. `AsyncLoading2.cpp::FlushLoading` distinguishes a targeted wait from a full drain. | Keep `AssetAsyncLoad.cpp::Flush` driving the same in-flight root. Preserve independent subscribers, cancellation and nested-load conflict handling. |
| Identity and values | `LinkerLoad.cpp::IndexToObject` dispatches to import or export creation. `Preload` clears NeedLoad before ordinary serialization. A recursive reference does not prove completion. | Keep exact private identity and explicit preload. Durin has native class metadata. Preserve Outer ordering and worker joins without prescribing a flag or annotation. |
| Package dependencies | `ImportPackagesRecursiveInner` follows imported package IDs. `WaitForAllDependenciesToReachState` coordinates cycles at setup, import readiness, PostLoad and completion. | Keep cycle handling in `AsyncPackageLoader.h`. Require identity before use, restored dependencies before validation and joint visibility for cycles. A particular graph search or cursor layout is incidental. |
| Cooked export dependencies | `ProcessExportDependencies` distinguishes Create and Serialize prerequisites for both commands. Runtime creation can serialize classes, defaults and archetypes early. | `PackageRead.cpp` schedules registry edges early. `AssetRuntime.cpp` checks the decoded projection. v19 accepts only Create/Serialize. Preserve that validation. In a new layout encode only dependency kinds with a real producer and consumer. |
| Completion | UE separates eligible async PostLoad from deferred main-thread work and waits for external reads. | Keep Durin's explicit worker eligibility, private graph validation and failure isolation. Private preparation must let validators inspect restored peers without PostLoad or publication. |

A removed field must not pull in a corrupt target. A surviving use of the
same target still counts. Stage 2 carries the admitted import slot through
binding and drops the path lookup during property transfer.

Existing cases in `PackageTests.cpp` cover shared requests, targeted flush
across GC, retry after cycle failures, removed nested references, recursive
Outer preload and private batch cycles. Reuse these behavior checks when
changing implementation.

## Goal

Use UE 5.8 as the reference for how objects, properties, archives and
linkers cooperate. Durin owns its file format. UE file compatibility is
outside scope. Document each deliberate difference with the caller,
asset behavior or measured cost that justifies it.

- **Save.** Prepare objects once. Harvest identities, references, names and
  versions through ordinary serialization. Finalize package tables, then
  serialize exports through a save linker that maps references to indices.
- **Load.** Read and validate package tables, resolve imports and establish
  export identities. Restore values through a load linker into unpublished
  objects. Respect dependency and PostLoad ordering before publication.
- **Ownership.** CoreDObject owns object and property transfer, index
  mapping and format rules. Engine owns asset resolution, loading policy
  and Cook preparation. Persistence owns staging, recovery and publication.
  Keep live object access within its permitted thread and lifetime.
- **Storage.** Normal loads and saves should work without a package-wide
  tree of editable values or a per-field replay transcript. Justify any
  buffering by the operation and lifetime that require it. Evaluate offline
  editing, inspection and relocation separately.

## Implementation Stages

### Stage 0: Review the UE 5.8 load and save architecture

- [x] Trace UE binary save through `PackageHarvester.cpp`, `SavePackage2.cpp`
  and `LinkerSave.cpp`. Harvest can skip bulk payloads. A later visit writes
  through finalized mappings. Durin's [save contract](../Runtime/ObjectSystem/PackagePersistence.md)
  already permits repeat visits for the same inputs and purpose.
- [x] Compare versioned property traversal in `Class.cpp`, Map handling in
  `PropertyMap.cpp` and schema headers in `UnversionedPropertySerialization.cpp`.
  UE versioned tags follow property links and carry sizes. Ordinary Maps
  can use iterator order or encode differences against defaults. Durin's
  v19 reader enforces sorted tags, canonical keys and ordered bulk placement.
- [x] Trace `FLinkerLoad` export creation, index resolution and preload,
  then the cooked async loader in `AsyncLoading2.cpp`. Compare ordinary,
  private and async Durin loads. Identify where cycles, dependency admission,
  unknown fields, validation, cancellation and failed publication are handled.
- [x] Trace a reference-heavy object and an external payload through both
  directions. Audit native callbacks, filters, versions, overrides and
  prepared data for repeatability. Specify what a harvest can skip, how
  late references fail and when workers may take ownership.
- [x] Decide which existing rules to retain, replace or retire. Cover field
  and native ordering, tag sizes and skipping, Map order and key collisions,
  whole-container versus per-entry Delta, inherited defaults, explicit
  overrides, omitted hard and soft dependencies, forward weak references
  and validation of omitted bulk. Trace readers, tools and build caches
  before relaxing reproducibility guarantees.
- [x] Record one paired save/load design, the reasons for differences from
  UE, a consumer list for detached values and a deletion list for obsolete
  mechanisms. Resolve open architecture questions before implementation.

### Stage 1: Define the package format and upgrade path

- [x] Select the paired format, identify redundant data and define bounds.
- [x] Inventory tracked inputs, consumers, conversion and recovery.
- [x] Select fixtures and capture the v19 storage baseline.
- [x] Record v19 behavior, timing and memory before replacement.

#### UE 5.8 reference and scope

Reviewed UE 5.8.0 CL 53629095 under `Runtime/CoreUObject`. Keep the familiar
package abstractions. Durin has native classes, exact mounted object paths
and loose packages. It has no requirement to read UE content.

| UE source | Adopt | Leave out |
| --- | --- | --- |
| `PackageFileSummary.h`, `SavePackage2.cpp` | Discover sections via the summary. Finalize export SerialOffset and SerialSize after writing. | Historical engine versions, localization and legacy loader fields without Durin consumers. |
| `ObjectResource.h`, `LinkerLoad.cpp` | Null index 0, positive one-based exports, negative one-based imports. Bind references by slot. | Dynamic class, Super and Template imports. Keep Durin class names and default pairing. |
| `PropertyTag.cpp`, `Class.cpp` | Named typed tags, fixed-width size backpatch and a None terminator. | Mandatory name sorting of fields and separate native regions. Keep native identity in the tag. |
| `AsyncLoading2.h`, `ZenPackageHeader.cpp`, `UnversionedPropertySerialization.cpp` | Schedule package reads from Cook metadata and separate identity from value readiness. | Zen containers, export command bundles and a second schema-dependent value codec. Revisit only with measured Game costs. |

#### Proposed v20 wire layout

Use one tagged codec for authored and cooked projections. Change the
[DAST version](../Runtime/ObjectSystem/Versioning.md#authored-package-policy)
because the field grammar and directory change. Keep the magic, extensions,
custom versions and family payload formats independent.

1. **Summary and discovery.** Retain the v19 little-endian summary field
   order minus DependencyOffset and DirectoryHash (13 uint32s and four
   XXH3-128 digests, 116 bytes). Names follow the summary, then Registry,
   Imports, Exports, Values and optional thumbnail table and images. Keep
   bounded catalog reads up to ImportOffset, including identity, flags,
   projection, versions, asset metadata and hard, soft and build facts.
2. **Tables.** Freeze name and path mappings before values. Keep canonical
   table order, one-based name IDs and signed variable-length object indices.
   Import rows need only exact path and optional class name IDs. Drop the
   reserved zero and null Outer. Export rows retain name, class, Outer,
   load flags and default mode, followed by absolute uint32 offset and size.
   Reserve the two words, stream each export, then patch its span. Require
   contiguous, non-overlapping spans covering Values in export order,
   valid earlier Outers and unique identities.
3. **Records.** Emit field name ID, declaring type ID, the v19 recursive
   type, one flags byte (v19 provenance plus bit 7 for native) and uint32
   payload byte count. A zero field name alone ends the record.
   Patch sizes after writing. Preserve
   Struct baselines, fixed dimensions, scalar encodings, array counts,
   complete keys and deterministic Map order. Use linked property and
   native serializer order. Roll back empty optional patches locally.
   Read within the containing span, reject duplicate identities and require
   exact consumption. Match native fields by identity where necessary.
   A removed field can skip restoration only after wire validation.
   Preserve relative order when rewriting detached records. Require
   reproducible writes for the same traversal and Map contents. Retire
   byte equality across arbitrarily reordered field lists in v20.
4. **Dependencies.** Remove the on-disk per-export route directory.
   During the existing validation walk collect import uses and their
   enclosing field identities transiently for authored admission. The owner
   filters removed routes before scheduling. Keep a target if any use
   survives. Local references need only export indices. Cook schedules
   package edges from the registry and checks the exact set against actual
   imported uses. Neither soft paths nor build inputs schedule hard reads.
   Catalog facts can include inherited hard targets absent from the stream.
5. **Integrity and bulk.** Retain inline and aligned raw `.dbulk` fields,
   content digests and lazy reads. Verify the complete companion for
   conversion and reuse. Keep the v19 thumbnail table and image checks.
   With the last 32 summary bytes reserved for SavedHash and HeaderHash,
   hash `[0,84)` plus `[116,EOF)` for SavedHash, then `[0,100)` plus
   `[116,ImportOffset)` for HeaderHash. Verify the header before discovery
   and SavedHash before full table or value parsing. Preserve existing
   size, count, string and depth limits. Check remaining bytes before
   allocation and use checked subtraction for all ranges. Reject unknown
   flags, invalid indices, overlapping sections, trailing bytes and bad
   padding. Never expose a failed candidate.

Retire prefix-only export directories and independent export slice hashes
with their consumers. The production uses found were Cook's dependency
check in `CookedAsset.cpp` and envelope check in `CookOutputStore.cpp`.
Check emitted imports in the writer, independently decode test outputs and
verify the full saved hash at the Cook trust boundary. Keep v19 checks until
cutover. Registry and thumbnail queries retain their own bounded reads.
Keep production on the previous revision during rehearsal and switch
once both Cook consumers are ready.

#### Corpus and migration

Read-only census at `58a5a16949`. Enumerate tracked `.dasset`, `.dmap` and
`.dbulk` paths. Check the v19 prefix, projection, file and companion lengths,
export rows and top-level field counts. These are storage measurements,
not integrity or load results.

| Input root | Main files | Exports | Main bytes | Companions | Bulk bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Engine/Content | 28 | 178 | 153784 | 1 | 1713340 |
| Engine/Plugins/Water/Content | 7 | 57 | 163368 | 0 | 0 |
| Sandbox/Content | 14 | 102 | 218204 | 6 | 6109686 |
| Engine/Tests/Data/Materials | 6 | 205 | 58941 | 0 | 0 |
| EngineTests/Data/TextureCookedBaseState | 3 | 3 | 1811 | 1 | 312465 |

The 51 authored assets and four maps have 542 default-relative exports,
2105 top-level reflected fields, no top-level native fields and no thumbnails.
Their dependency sections occupy 15845 bytes. Removing those sections and
shrinking summary, import and export rows saves 27837 bytes before changes
to records (55 × 20 + 26 × 2 + 542 × 20 + 15845). Top-level size words
alone add 8420 bytes. Measure nested records and final sizes independently.

1. Freeze a path and digest manifest from a clean checkout with LFS objects
   present. Resolve Engine, Sandbox, Water and test mounts.
   Reject missing files, pointer
   stubs, orphan companions, unexpected versions or projection mismatches.
   Validate each complete v19 closure before any write.
2. Use a temporary offline v19 decoder feeding the shared v20 encoder
   on a staged copy. Preserve stored identities, omissions, old names,
   custom versions, defaults, Forced intent, references, metadata and
   payloads without constructing objects or applying PostLoad migrations.
   Preserve exact mount identities, including `/Plugins/Water/`,
   `/NestedSurface/` and `/TexturedSurface/`. A normal DurinAssetTool
   resave needs a readable catalog and can bake in newer defaults.
   The [three source-free texture fixtures](../../Engine/Tests/Native/EngineTests/Data/TextureCookedBaseState/README.md)
   exercise loading and lazy installation, with no dependency on historical
   pixels. Reconstruct deterministic inputs and recook them with the current
   writer. Preserve dimensions, inline versus external placement and native
   PlatformData ownership. Rebuild ordinary generated Cook products too.
3. Compare decoded logical contents by object path and field identity across
   versions. Compare payload bytes independently of physical offsets. Reopen
   in fresh processes and compare defaults, material overrides, redirects
   and level references. Validate all staged outputs before switching.
   Recheck source digests, keep recoverable originals and replace package
   sets under exclusive access. On interruption restore the entire manifest
   before mounting. A rerun verifies already converted outputs and rejects
   mixed or unknown inputs outside recovery.
4. Verify readers and tools against the updated packages and fixtures. Invalidate
   AssetRegistry caches through DAST, bump Cook package and map serializers
   (currently 9 and 10), invalidate source projections and rebuild registry,
   manifests and generated cells. Keep unrelated family DDC versions.
   Verify clean restart, stale reuse rejection, fresh reuse and explicit
   rejection of v19 by production. Retire the offline reader and converter.

#### v19 baseline

Measured at `de6aff2b8b` on an i5-13400F, Windows MSVC x64,
`Win64-Debug-DurinEditor`. All 32 isolated WaterZoneTests probe cases
passed serially. Every save committed and each final copy reopened after
unload. The Stage 0 behavior results above still apply. The probe was
removed and the target rebuilt. Local samples, working sets and methodology
are in `Build/V19Baseline-de6aff2/` (summary.csv, sections.csv, README.md).

Milliseconds, median/p95 (nearest rank). Five timing processes per input.
First is the first blocking LoadPackage after copying and scanning the
registry, with no disk cache flush. Warm unloads the root only. Dependencies
can stay resident. Finish compilation and unload outside the timed interval.
After two warmups per operation, pool eight warm loads and eight alternating
sync/async pairs per process (40 each). Save the last loaded object in place.
Async return measures SavePackageAsync alone. Total includes drain and result.

| Asset | First | Warm | Sync | Async return | Async total |
| --- | ---: | ---: | ---: | ---: | ---: |
| M_Surface | 155.09/169.60 | 143.36/153.90 | 199.35/249.24 | 192.09/231.09 | 197.97/240.87 |
| GrayboxStage15 | 112.82/117.32 | 56.98/69.15 | 43.10/49.07 | 38.30/42.06 | 44.09/47.71 |
| WaterBodiesDemo | 53.54/56.35 | 40.41/46.83 | 34.48/39.59 | 29.72/35.24 | 35.21/41.12 |
| DefaultSkyCube | 13.21/18.34 | 6.64/7.54 | 27.78/30.56 | 15.73/17.50 | 28.01/32.38 |

Maximum sampled process private commit (MiB) / maximum increase over
operation start (KiB). Three separate processes per input, one first load
and four measured iterations each. Sample endpoints and approximately every
100 µs. Reuse can hide allocations and sampling can miss spikes. Image bytes
are the reader's retained estimate before/after resave, excluding external
contents. File lengths below measure logical output, not buffer capacity.

| Asset | First | Warm | Sync | Async total | Image bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| M_Surface | 192.7 / 11332 | 193.6 / 132 | 197.6 / 212 | 198.2 / 552 | 157429 / 157500 |
| GrayboxStage15 | 198.4 / 17236 | 199.5 / 4 | 200.4 / 68 | 200.4 / 328 | 33236 / 33236 |
| WaterBodiesDemo | 193.1 / 11856 | 194.9 / 4 | 195.4 / 180 | 195.3 / 76 | 30170 / 30170 |
| DefaultSkyCube | 191.7 / 10348 | 193.2 / 0 | 196.5 / 3372 | 196.5 / 3368 | 6956 / 7106 |

Original sections in bytes, plus a 136-byte header per file. No thumbnails.
Main shows original/resaved lengths. External length was unchanged.

| Asset | Names | Registry | Imports | Exports | Dependencies | Values | Main | External |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| M_Surface | 11421 | 102 | 1 | 7038 | 8874 | 21984 | 49556 / 49593 | 0 |
| GrayboxStage15 | 3412 | 85 | 25 | 1116 | 394 | 3545 | 8713 / 8713 | 0 |
| WaterBodiesDemo | 2388 | 92 | 17 | 1368 | 291 | 2886 | 7178 / 7178 | 0 |
| DefaultSkyCube | 1379 | 311 | 1 | 72 | 9 | 439 | 2347 / 2408 | 1713340 |

For Stage 2 convert pristine inputs before timing. Use the same mounts,
preset and sample schedule. M_Surface (188 exports, 421 dependency entries)
and DefaultSkyCube already change size on v19 resave. Compare decoded
contents separately. Check caller cost on M_Surface and peak growth on
DefaultSkyCube alongside GrayboxStage15 (six imports) and WaterBodiesDemo.
Reuse existing checks for nested Maps, defaults, native fields, cycles,
selective thumbnails and failed saves.

### Stage 2: Implement and verify the paired linkers

- [x] Trace UE 5.8 linker ownership and identify the Durin paths to remove.
- [x] Review two-visit safety, direct Delta and Map writes and capture removal.
- [x] Trace the shared property path and determine where to remove the output tree.
- [x] Review PackageFormat, table finalization, binary storage and hash coverage.
- [x] Review Core storage, byte encoding, archive and name responsibilities.
- [x] Review UE memory positioning and audit both binary wrappers and their consumers.
- [x] Implement shared binary encoding, the memory archive hierarchy and bounded transfer.
- [x] Migrate both projects and delete FBinaryWriter and FBinaryReader.
- [x] Implement checked Core name reconstruction and share UTF-8 validation.
- [x] Implement a paired v20 round trip on isolated inputs. Start with
  M_Surface and GrayboxStage15, then exercise WaterBodiesDemo and external
  bulk. Use the same entry points for byte output and persistence.
- [x] Assign final live indices after harvest and remove per-export field
  and record indexes. Exercise the same four converted inputs again.
- [ ] Move private and shared loading, sync and async saving, inspection,
  editing and relocation to the paired implementation. Exercise Stage 0
  behavior, malformed inputs, cancellation, retry, dirty revisions and
  recovery. Remove displaced code with its last caller.
- [ ] Repeat the Stage 1 measurements on matched inputs. Explain regressions
  in caller time, completion, peak memory or retained bytes. Check decoded
  output and determinism independently of the writer.

#### First paired round trip

On `d42bc556fe` plus this change, an offline probe converted 55 main files
under `Build/V20Probe/Copies`. The temporary WaterZoneTests fixture mounted
only copies for Engine, Game, Water and TexturedSurface. Four isolated
processes used Win64-Debug-DurinEditor. Each loaded, saved synchronously,
unloaded, loaded, saved asynchronously, drained publication, unloaded,
loaded and unloaded again. Both published main digests matched the in-memory
closure and each other. The fixture was removed after the run
(`20261230-203710-963738-28836-ctest.log`).

| Asset | Original v19 bytes | Converted v20 bytes | Resaved v20 bytes | Exports |
| --- | ---: | ---: | ---: | ---: |
| M_Surface (TexturedSurface) | 49556 | 44354 | 44627 | 188 |
| GrayboxStage15 | 8713 | 8964 | 9035 | 31 |
| WaterBodiesDemo | 7178 | 6977 | 7448 | 38 |
| DefaultSkyCube | 2347 | 2436 | 2501 | 2 |

An independent byte walk verified header and saved digests, contiguous
export spans, final record terminators and companion length and hash across
the 55 files after resave. DefaultSkyCube retained 1,713,340 companion
bytes. A separate recursive decoder compared converted and resaved records
by field identity, including type, provenance and nested values. All import
tables and export identities matched. Both maps and the material had identical
field values. DefaultSkyCube gained an explicit empty Source.RetainedDDS array.
Its external bytes were identical. Confirm that default during migration.

Harvest retained extra names for omitted fields. The name tables grew by
232, 57, 471 and 53 bytes respectively in table order. Wider indices added
4 bytes to material export rows and 14 bytes to Graybox values. MaterialDomain
added 37 Registry bytes. The empty array added 12 bytes. These comparisons
cover the four samples only. Timing and memory remain open.

PackageWriterContractTests, PackagePersistenceTests, AssetPackageTests,
PackageLinkerContractTests, PackageRegistryContractTests and CoreObjectTests
passed together (`20261230-203756-282845-14644-ctest.log`). The full
editor preset build passed, followed by a rebuild of the changed
WaterZoneTests source without the probe.

#### Final save indices and streaming restore

At `62dcdd9d70` plus this change, the harvester schedules objects without
assigning provisional wire indices. Once reachability closes, sort paths
and assign final slots before creating registry rows and writing references.
Only the detached writer translates incoming local indices. CoreDObject
validates each sized field and exposes the same decoder to Engine. The
owner restores directly or binds distinct schema identities before worker
dispatch. Reused objects receive schema checks without value application.
Record-local state expires on scope exit. There is no persistent field or
record index and no second expansion into sorted occurrences.

Repeated the [four-asset rehearsal](#first-paired-round-trip) from pristine
inputs on Win64-Debug-DurinEditor (`20261230-205645-883681-18548-ctest.log`).
All four sync and async saves matched their memory digests. The 55-image
integrity check and independent field walk reproduced the previous lengths
and the same empty RetainedDDS addition. The companion remained byte-identical.
The same six native targets passed (`20261230-205735-904295-23004-ctest.log`).
Removed the temporary fixture and rebuilt WaterZoneTests and all production
targets. No timing or memory comparison was made in this run.

#### What the UE linkers own

Source review at UE 5.8.0 CL 53629095, relative to CoreUObject/Private.
These are the ordinary binary paths. The operations span several owners.

| Source | Responsibility |
| --- | --- |
| `UObject/SavePackage2.cpp`, `UObject/SavePackage/PackageHarvester.cpp` | HarvestPackage runs a saving reference collector through export serialization. BuildLinker finalizes table order and populates ObjectIndicesMap. The save operation owns those phases. |
| `UObject/LinkerSave.cpp`, `UObject/SavePackage2.cpp` | MapName and MapObject translate live references. WritePackageHeader reserves rows. WriteExports measures each serialization with Tell. After bulk and additional data, UpdatePackageHeader seeks back to rewrite tables and summary before FinalizeFile. WriteCookedExports can use a separate archive and rebase offsets. Ordinary saves need no such split. |
| `UObject/LinkerLoad.cpp` | Tick advances ProcessPackageSummary through tables, fixups and finalization. Object reads call ResolveResource → IndexToObject → CreateImport/CreateExport. Preload saves position, seeks, clears NeedLoad before ordinary Serialize, checks consumed size and restores position. Recursive lookup can return an identity with unfinished values. |
| `Serialization/AsyncLoading2.cpp` | ConditionalCreateExport and ConditionalSerializeExport separate identity and data work. EventDrivenSerializeExport uses FExportArchive. Keep Durin's existing scheduler and private graph lifetime. A second async linker or a clone of Tick would duplicate them. |

#### One live save path

Source audit of Durin `5d668b0c5f` and the UE revision above. The existing
authored serializers appear suitable for two visits under stable inputs.
This is a static assessment. Calling CapturePackage twice would repeat
preparation, payload reads and graph construction.

**UE details.** In `SavePackage2.cpp::HarvestPackage` roots seed a queue.
ProcessExport can discover further exports while processing class, Outer,
archetype and object data. The collector in `PackageHarvester.cpp` sets
saving, persistent, reference collector and skip-bulk flags. Its operators
collect names and object uses, including the Cook and shared-root weak
exceptions. The summary gets the collected custom versions. Both archives
check transient property overrides. `LinkerSave.cpp` maps names and objects
through finalized indices and forwards byte writes to Saver. UsingCustomVersion
diagnoses late versions and UpdatePackageHeader rejects them.

**One preparation, two visits.** Route both FSaveContext::Prepare and
SerializeAssetPackageClosure (including WorldPartitionCook snapshots)
through the same CoreDObject operation. Keep file access, stamps, staging,
recovery, dirty checks and publication outside it.

1. Run RoutePreSave once, allow added exports, finalize selection, gather
   build dependencies and run PrepareExports once. Prepare defaults,
   overrides, redirect results and asset metadata once. Keep the selected
   graph, target and inputs alive through encoding. Check topology and
   selection after each visit. Preserve the captured revision for commit.
2. Use SerializeObject with the package purpose on both visits. Share the
   field selection and structured formatter. Harvest identities, tag and
   type names, name values, versions and catalog facts. Drain any reachable
   export queue before assigning final indices. Resolve ordinary weak uses
   against that frozen set during writing. Reject missing required mappings
   and late versions. Never retry by running PreSave again.
3. Write directly to main and companion buffers, finalize hashes and hand
   owned bytes to staging. Keep both visits on the permitted object thread.
   Do not assume faster async submission until measured against Stage 1.

**Repeatability audit.** `Archive.cpp::SerializeObject` dispatches by
IsCooking. Reviewed 12 Serialize and six SerializeCooked override declarations
in production headers across Engine, plugins and Sandbox.

| Surface | Decision |
| --- | --- |
| Object and component overrides | Keep package purpose, editor filtering and version semantics. Actor PIE, editor selection transactions and load-only repairs stay inactive. Static mesh, material expressions and primitive components declare versions in archive state. Use fresh visit state and check against harvested versions. |
| Authored materials | Material and function validate on authored saves. Material validation builds candidate expression data. Instances validate parameter storage. Preserve rejection and run expensive save-only validation once on final write. Keep load checks intact. Changing purpose to Discovery could hide errors. |
| Cook serializers | Material parameters use sorted local copies. GetCachedExpressionData can rebuild a stale cache on the game thread. Resolve it during preparation and keep it current. Texture, mesh and material program serializers borrow prepared data. CookedPreparation must enclose both visits before releasing it. Cook changes remain in Stage 4. |
| Bulk | EditorBulkData and BulkData already honor Skip. The current PackageCapture bulk handler still requires bytes. Harvest must accept a skipped payload without hashing, allocating IDs or reading it. On write validate source bytes even for omitted values. Assign generated Cook IDs in final order. |
| Callbacks | PrepareExports can start and poll Cook work. Keep it outside traversal. ObjectFilter and PropertyFilter are arbitrary functions. Only test assignments were found beyond production forwarding. Prefer removing unused options after checking callers. If retained, resolve filtering once for the selected objects and root properties. Reuse supplied replacement snapshots. |

Revision checks cannot detect every untracked scalar mutation. Before
cutover use a temporary probe on the Stage 1 copies to compare source state,
versions, dependencies and reopened values, including weak-before-hard uses.
Check preparation and bulk read counts. Remove the probe. Avoid a permanent
per-field replay log.

**Direct Delta and Map writes.** UE `Class.cpp::SerializeTaggedProperties`
walks linked properties, checks eligibility, defaults and override intent,
then measures each tagged payload and patches its size. `PropertyMap.cpp`
can clear defaults when intra-property Delta is off. Its ordinary differential
path collects missing keys and changed entries and transfers live pairs.
Use the following Durin rules.

- Preserve the current Delta gate (authored Delta with no save overrides).
  Explicit Forced intent and AlwaysSerialize survive equality. Compare
  persistent values before opening tags. For equal values, harvest inherited
  hard facts and validate omitted bulk on write. Skip other work unless
  required descendants can survive. An unsupported comparison still fails.
- Keep parent defaults for eligible Struct patches and complete container
  elements. For tentative tags save offsets and required-child state on the
  open scope. On close patch length or rewind empty optional output,
  including any tentative companion padding and generated ID counter.
  Roll back tentative soft facts in harvest. Keep inherited hard facts.
  Store offsets across buffer growth. No detached property nodes are needed.
- Omit an equal Map where allowed. A retained Map replaces membership so
  later default additions cannot leak into it. In PropertySerialization.cpp
  enable CanonicalMapOrder on both visits. SerializeMapEntry uses the token
  announced by NotifyCanonicalMapKey for the corresponding value path.
  Without it ToDurablePath can fail with MapKeyUnavailable and harvest
  can miss a Forced descendant. BuildUniqueMapKeys rejects collisions.
  Stream borrowed rows through the existing element or ordered numeric
  path. Release scratch at Map exit. Check a default-equal nested Forced
  field in the temporary probe.

**PackageCapture removal estimate.** At the audited revision the file has
1617 lines. These are source ranges, not predicted net savings.

| Lines | Disposition |
| --- | --- |
| 411–552 (142) | Replace FPackageSaveOutput including value pointers, container materialization and forward weak patches with open scopes and frozen lookups. |
| 1092–1260 (169) | Keep one formatter. Replace tree assignments and packed copies with name collection and direct encoding. |
| 553–1091 (539) | Split selection from output. Keep default pairing, field policy, validation and diagnostics. Remove Output-dependent decisions and per-value assignments. |
| Remaining 767 | Reuse graph, type, metadata, preparation and error handling as needed. Fold orchestration into the save operation. Retire the detached capture entry with its final Cook caller. |

The first two regions cover 311 lines of replacement scope. Delete the
separate live name rebuild and detached replay in persistence as well.
Keep a single wire codec for detached editing and the live writer.

#### Shared archive and formatter

Source review at Durin `bdaf435d94` and UE 5.8.0 CL 53629095. Use the
existing private FPackageArchive and FPackageSaveFormatter for both passes.
PackageHarvester and LinkerSave describe two responsibilities here. Each
visit gets fresh archive state. The preparation and package tables survive
between visits. Pass the finalized tables and output writers only to the
write visit. No new public archive base, output interface or adapter chain.

**UE call path.** FPackageHarvester derives from FArchiveSavePackageCollector
and FLinkerSave from FLinker and FArchiveUObject. Both reach the same object
code through FArchiveUObject. In CoreUObject, SavePackage2.cpp installs a
binary formatter over the linker for binary packages. WriteExports selects
the record overload for compatible classes or uses
FArchiveUObjectFromStructuredArchive for the FArchive overload. On the
collector path, ProcessExport calls Serialize on the collector. The UObject
bridge in Obj.cpp and ObjectMacros.h opens a record through
FStructuredArchiveFromArchive. These bridges support both serializer APIs.

In Core, StructuredArchiveFromArchive.cpp holds the binary formatter,
structured archive and root slot. Formatters/BinaryArchiveFormatter.h
leaves record and field entry empty, forwards counts, names and objects to
the inner archive and requires no document tree. Class.cpp owns tagged
property selection and size patching. The formatter cannot infer a property
tag from a field label alone.

**Durin call path.** Retain the single SerializeExports loop with a fresh
EnterObject scope per export. SerializeObject already opens the record and
dispatches Serialize or SerializeCooked. Reflected TransferReflectedField
and native VisitField converge at VisitDeclaredField. OpenField pushes
identity and calls OnEnterField before the visitor runs. OpenSlot uses
OpenBoundSlot, bypassing formatter EnterField. Scope exit calls OnLeaveValue
before popping the property path. Keep rejecting unbound field names.

| Existing site | Shared work | Harvest | Write |
| --- | --- | --- | --- |
| OnResolvePropertySaveValue and OnEnterField | Resolve replacements before Delta. Select Exclude, Visit or Emit. Only Exclude suppresses the visitor. | Collect identities and type names for emitted tags. | Write tag and reserve size for Emit. Visit suppresses output throughout the subtree. |
| OnSelectElement and OnReflectedPropertyValue | Check element shape, Map side and baseline. Container elements start a complete subtree. | Follow the same child policy. | Write the baseline when entering the Struct record. A Map pair record has no Struct header. |
| FPackageSaveFormatter | Validate leaf type, count and assignment once. | Collect FName values. Discard ordinary scalar data. | Use DAST name IDs, variable integers, canonical floats and counts. Share low-level encoding with detached writes. |
| FPackageArchive | Receive object, weak, soft, raw and bulk calls through existing archive hooks. | Gather reference facts and skip payload reads. | Map references to frozen indices. Bound raw writes and validate bulk even on Visit. |
| OnLeaveValue and OnLeaveObject | Propagate retained children and check completion. Unwind on error without finalizing partial data. | Discard tentative soft facts for omitted patches. | Terminate records, patch sizes or rewind. Measure export spans at the loop boundary. |

**Delete the output model in place.** Replace the tests of Scope.Output
and Parent.Output with the effective selection inherited by the current
scope. A harvesting field can be Emit even though it has no byte writer.
Use the same close rule in both passes. Count retained children to decide
empty patches independently of bytes. Keep type and policy, count and
position, assignment, required descendants and applicable checkpoints on
the existing stack. Borrow field descriptors only during selection. Do not
store tag nodes, element arrays, packed destinations or weak fixup paths.
Use FObjectArchive's duplicate checks and FStructuredArchive's slot and
array checks. Retain the package checks for logical type and Map key/value
order. Numeric fast paths must consume the same rows as element traversal.

**Encoding constraints.** Durin's Core FBinaryArchiveFormatter forwards
FName to a nonvirtual operator that serializes text. Its ordinary integer
and count encodings also differ from DAST. Keep the thin package formatter.
Byte and Bulk slots can call the archive directly. An opaque Bytes value
may receive several raw writes. Preserve its own framing inside containers.
Use local scratch only for an unknown-length opaque value if needed.

#### PackageFormat and binary storage

Review at Durin `d0807a295f` and UE 5.8.0 CL 53629095. Keep one package
encoder in CoreDObject and one memory archive hierarchy in Core. Both the
live archive and offline editing use the same table emission, tag and
leaf encodings, companion layout and finalization. Only their traversal
and source identity resolution differ. The offline converter feeds the
same v20 encoder.

**UE reference.** In SavePackage2.cpp, BuildLinker sorts export-used
names first and header-only names second, then builds NameIndices. It sorts
imports and exports before assigning ObjectIndicesMap. WritePackageHeader
emits the name entries. LinkerSave.cpp looks up the display ID, fails on
an unmapped name and writes the index and number. LinkerLoad.h reconstructs
both. ObjectResource.h serializes the signed FPackageIndex as int32. Soft
paths can use a separate indexed list. Durin keeps its one sorted UTF-8
table, nullable ID zero, signed variable indices and exact soft paths.
There is no consumer for a separate header-only name region here.

**Build tables once.** Refactor Freeze into finalizing harvested data.
Keep AddName validation, BytewiseLess, recursive CollectTaggedType,
ResolveExportPaths, unique identities, top-level coverage and version
checks. Include registry names, paths, optional classes, tag owners,
field names, nested types, FName and soft values. Deduplicate names
independently of import order. Remove the ImportStart assumption that
import paths occupy consecutive entries in the name collector. Assign
one-based IDs after sorting. Keep binary search over immutable names.
Change FindNameId so a nonempty miss fails with object and field context.
Zero must never turn a late field name into a record terminator.

Sort exact import and export paths, require earlier Outers and assign
final FPackageIndex slots. Bind local objects and admitted external
targets once. Derive Outer, registry export IDs and hard references from
those same slots. Reuse TryImport, TryExport, ToRaw and TryFromRaw.
Remove provisional wire indices, ImportRemap, ExportRemap and RemapIndex
from live value transfer. Detached input already contains indices, so
translate those at its boundary. Resolve ordinary weak references after
freeze. An unmapped required target fails before staging.

**Name and Map decisions from the v19 review.**

- FName values in v19 live capture store ToString and leave NameNumber
  zero. PackageReader accepts a separate number but the load formatter
  constructs FName from Text alone. For v20 use GetPlainNameView and
  GetNumber for values, preserving display case. Decode the internal
  number explicitly in Core without parsing the plain name again or
  silently truncating it. The public two-argument constructor expects an
  external number. Preserve full text for paths and field identities.
  Convert legacy text using v19 semantics. Flag nonzero legacy numbers
  for inspection before conversion. Distinguish no suffix, _0 and _04.
- Property.cpp generates Map tokens using reflected Struct ordinals and
  FName comparison entries. CanonicalMapKey.cpp uses sorted tags and
  stored name bytes. PackageReader rejects non-increasing tokens. Direct
  emission can therefore produce a different order from validation.
  Share FCanonicalMapKeyWriter rules across live, detached, validation
  and override lookup. For Struct keys order eligible members by declaring
  type and field name for token generation only, with dense ordinals and
  fixed indices. For name keys use deterministic ASCII case folding of
  plain bytes and the internal number. Keep display spelling in payloads.
  Reject collisions. Probe reversed declaration order, case variants and
  numbered keys across fresh processes. Never re-sort encoded values.

Use the [Core foundations](#core-foundations-for-the-paired-linkers)
below for storage and primitive encodings.

**Replace the v19 encoding sequence in place.**

| PackageFormat.cpp | Reuse or remove |
| --- | --- |
| CollectValueNames, CollectTag, WriteTaggedType | Harvest live values as visited. Keep detached traversal local to editing. Reuse recursive type encoding with checked name resolution. |
| EncodePackage | Keep registry metadata, asset management and tag helpers, sorted dependency lists and final registry projection. Emit Stage 1 import and export rows directly. |
| WriteExports, WriteTag, WriteValue | Reserve offset and size in each row. Stream into the main writer, patch from Tell and terminate records. Share scalar, tag and bulk routines. Remove live recursive replay, property sorting, native partition, FDependencyWriter, dependency routes, per-export digests and separate Dependencies and Values buffers. |
| Bulk and thumbnails | Reuse descriptor checks and verified content hashes. Append aligned companion bytes once. Compute thumbnail offsets from checked lengths, write the table, then append the same ordered images directly. Drop Directory and Images scratch buffers. |
| WritePackageInternal | Keep alias rejection, diagnostics and success-only transfer of bytes and metadata. No extra writer facade or second versioned production encoder. |

**Finalize after patching.** UE UpdatePackageHeader places a zero SavedHash
on the normal hash path. FinalizeFile hashes the memory or file range up
to PayloadTocOffset when present, otherwise to EOF, and writes FIoHash
back. Separate bulk bytes are outside that range. Follow this ordering
with Durin's own Stage 1 hash coverage. Reuse PackageFileSummary.cpp
SerializeFields, HashSections, Finalize and matching verification. Remove
DependencyOffset, DirectoryHash and their layout checks. Finish companion
and thumbnail digests first. Compute SavedHash over the finalized prefix
and body, then HeaderHash including SavedHash. Retain the distinct digest
of the completed main file for disk identity in PackagePersistence and
PackageRead. AssetRuntime compares that digest and CookDependencyDiscovery
uses SavedHash. No hashing of provisional bytes during traversal.

#### Core foundations for the paired linkers

Static review at Durin `defaa8957` and UE 5.8.0 CL 53629095. Implement
the shared primitives before the first v20 round trip. Keep one path from
typed encoding through the memory archive to storage. Preserve the existing
[serialization responsibilities](../Runtime/ObjectSystem/Serialization.md)
for DDC, transactions, shader data and other binary families.

**UE comparison.** Paths below are relative to UE Runtime/Core.

| UE source | Observation | Durin decision |
| --- | --- | --- |
| Serialization/Archive.h, MemoryArchive.h, MemoryWriter.h | FArchive carries state and byte order. FMemoryArchive supplies an offset. TMemoryWriterBase grows or overwrites at that position. | Keep positions and mutation capabilities distinct. Memory storage owns patching. Counting and hashing remain forward-only. |
| Serialization/MemoryReader.h, LargeMemoryWriter.h | FMemoryReaderView borrows bounded input. FLargeMemoryWriter can reserve storage independently of its position. | Borrow validated regions from the retained image. Separate capacity from written extent. |
| Serialization/Archive.cpp, VarInt.h | SerializeIntPacked64 puts continuation in the low bit. VarInt.h uses a leading length prefix. | Neither matches Durin's high-bit continuation and low groups first. Retain the current canonical variable integers and ZigZag. |
| UObject/NameTypes.h, Serialization/MemoryArchive.h | Memory archives can transfer names as strings. CreateFromDisplayId accepts an internal number. Package linkers map names separately. | Keep generic text transfers compatible. Use checked name construction for package values. |

**Core implementation.** BinaryEncoding shares fixed-width encoding and
decoding, random-access reads, ZigZag and canonical variable integers across
the archive and format paths. CompactBinary uses the fixed-width decoder.
Keep float bits intact in Core. DAST owns NaN normalization. CompactBinary
owns its finite-value policy.

FArchive derives persistence and Cook flags once. UsingCustomVersion looks
up one registered version under the registry lock. Strings, buffers and
blobs share bounded length-prefixed transfer. Sequence counts remain distinct.

**Memory archive hierarchy.** The binary wrappers and canonical memory classes
are removed. BinaryFormat retains the shared family header. FBinaryArchiveFormatter
still handles positional structured serialization. See the [serialization contract](../Runtime/ObjectSystem/Serialization.md#archive-and-object-serialization).

| Owner | Position and storage |
| --- | --- |
| FArchive | Expose virtual Tell, Seek and TotalSize. Distinguish position reporting from seek support. Report unsupported operations explicitly. Counting and hashing remain forward-only. |
| FMemoryArchive | Own the sole offset, implement Tell and checked Seek within the current extent, including EOF. A failed seek leaves position and bytes unchanged. |
| FMemoryWriter | Borrow the caller's FByteBuffer. Start at zero by default, with explicit append starting at the existing end. Write at the offset and advance it. Grow only past the old end. TotalSize reports buffer length. Truncate explicitly shortens the tail and moves to the new end. |
| FMemoryReader | Borrow a bounded FByteView. TotalSize reports its length. Derive remaining bytes from the offset. ReadRegion advances only on a successful bounded borrow. Nested readers can use independent relative offsets. |

For a size patch save the end position, seek to the reserved word,
serialize the checked fixed-width length, then restore the end. Seeking
back never discards later bytes. Use Truncate for an abandoned Delta.
No PatchU32 family. Before mutation check offset, length, container
capacity and limits by subtraction. Charge the resulting extent for a
rewrite, so a full buffer can still be patched. Reject holes and preserve
the first failure. Discard failed output. Never hash an unfinished stream.

**Migration scope.** Engine and Sandbox use caller-owned output and borrowed
input wherever the wrappers were used. Package, registry, DDC, shader, thumbnail,
texture, mesh, physics and Cook state retain their schemas. Cook redesign stays
in Stage 4. Bulk alignment now uses SerializeAlignment with the 4096-byte policy
in CoreDObject. The string cap does not bound aggregate byte streams.

Object-aware snapshot and duplicate archives remain on FObjectArchive. Their
append-only output and transaction-specific input diagnostics do not require
a second FArchive or another cursor. Revisit shared raw movement when wiring
the linkers. Preserve reference handling and bounded duplicate reads.

**Exact name reconstruction.** UE 5.8 `FName::CreateFromDisplayId` derives
comparison identity from the display entry and accepts an internal number.
Durin's `FName::TryCreateFromPlainName` accepts bytes before interning, so
the linker need not expose or persist process-local pool IDs. It checks the
full-width number before narrowing, then uses the existing display and
comparison pools. Ordinary constructors keep their suffix and truncation rules.

`StringUtils::IsValidUtf8` in Core validates length-delimited text. The
NUL-free variant serves checked names, qualified type names, CompactBinary
and process launch. Package tables and path validation retain their own
size rules. Do not apply the 1023-byte name limit to every table string.

**Next linker checks.** Validate table IDs in CoreDObject. Pass the original
display bytes and internal number separately when materializing a name.
For stable comparison keys use the same ASCII folding as FName equality.
Keep inspection and conversion on validated bytes without filling the
global name pool. Compare package bytes and decoded values on isolated inputs,
including literal suffixes and case variants. Existing v19 text alone cannot
recover all such distinctions.

#### One live load path

1. Give the validated image ownership of the main buffer from
   `PackageRead.cpp`. Use checked export spans into it. Charge the retained
   allocation once through the last reader, including worker joins and
   cancellation. Keep external bulk resource-backed. Compare retention
   against v19, which can release individual exports earlier.
2. Use one CoreDObject tag decoder for validation and restoration. Validate
   all bytes before exposing objects. Pass only import uses and enclosing
   identities needed for admission to Engine. Apply the same schema rules
   for redirects and removed fields during admission and restore. Discard
   routes after admission. Avoid v19's per-export byte copies, persistent
   Fields/Records arrays and second PrepareFields expansion.
3. Carry source slots from ValidateLinker through BindImports. Resolve paths
   once per active target, fan redirects back to every original slot and
   retain pins. Deduplicate package scheduling separately. Keep private
   resolver errors and per-use class checks. Replace the load archive's
   path lookup with a slot read. Leave world, mount and plugin policy in
   Engine. CoreDObject needs only the tables, bindings and preload hook.
4. Keep CreateLinkerSkeleton, Outer-first preload, recursion break and
   worker join in the existing loader. Use independent bounded cursors
   for recursive exports. Restore reflected tags in stored order through
   SerializeObject. Use record-local lookup for named native requests,
   inherited Struct checks and omitted fields needed by PostDeserialize.
   Preserve override restoration and exact consumption. Both
   PreparePackageGraphs and AssetRuntime use this loader. Keep PostLoad,
   cancellation and publication outside the byte reader.

#### Cutover and deletion

Implement the pair together on a development branch. Use converted copies
for rehearsal. Keep the previous revision as the working v19 editor during
migration. No runtime version dispatch, dual writes, fallback reader or
permanent benchmark. Switch the deployment once in Stage 4.

- Separate table rows from editable properties in `PackageLinker.h`.
  Inventory needs rows. Hard-target and reference queries need a visitor.
  Keep bounded catalog reads and full validation where each is promised.
  Materialize editable records only for callers that mutate them. Reuse
  the same tag codec for offline conversion and detached writes.
- `CookedPreparation.cpp`, `AssetPackageCook.cpp` and `CookedAsset.cpp`
  still capture, remap and write detached values. Move required remaps
  before table freeze or into reference transfer in Stage 4. Retire the
  old live capture API and directory consumers then. Keep the v19 decoder
  offline only for the Stage 3 conversion and Stage 4 recovery window.
  Remove it after the migration checks pass.

### Stage 3: Rehearse authored asset migration

- [x] Expand v20 type-relative elements against the original v20 defaults,
  including nested parent patches. Reject lost overrides or changed values.
- [x] Convert copies before changing originals. Compare resolved identities,
  field values, authored intent, dependencies, thumbnails and bulk contents
  after reopening. Exercise interrupted writes, rollback, repeat runs and
  unsupported sources. Stop on unexplained loss.
  The temporary offline converter staged 55 authored packages and maps.
  It expanded 115 type-relative elements and 275 nested parent patches using
  the enclosing defaults. The v21 linker reopened all outputs and reproduced
  their bytes on a second write. Imports, resolved exports, registry data and
  dependencies matched. There were no embedded thumbnails. External bulk
  bytes were identical. A separate comparison across all 58 packages checked
  5,625 original tags including values, types and provenance, and found 775
  additional fields. Simulated interruption and unsupported input rolled
  back the rehearsal set. A repeat publication changed zero files.
- [ ] Verify editor open, save, reopen and asset relocation on the rehearsal
  set for Engine and Sandbox. On Win64-Debug-DurinEditor, the Sandbox
  project reached first presentation and exited normally after three ticks.
  The combined run passed all 13 targets covering World, viewport, asset
  packages, asset workflow, references, Cook, textures, static meshes and
  materials. This does not cover interactive relocation of each migrated asset.

### Stage 4: Integrate Cook, verify Game loading and switch formats

- [x] Regenerate the three cooked texture fixtures for v21 and rerun their
  loading and shutdown tests. The synthetic Cook produced identical bytes
  after the package headers and an unchanged volume sidecar. Redeploying
  the fixtures replaced stale v20 copies in the local TextureTests directory.
- [x] Rebuild the [three cooked textures](../../Engine/Tests/Native/EngineTests/Data/TextureCookedBaseState/README.md)
  from synthetic sources. On `3bd1437a1d` plus the fixture changes,
  two Win64-Debug-DurinEditor runs of `TextureFixtureGeneration.DISABLED_CookBaseState`
  produced identical SHA-256 hashes for all four files. Both
  `TextureTests FTextureCookedBaseStateTests.*` cases passed with the deployed
  copies. This covers fixture loading and shutdown only.
- [ ] Reassess generated export registration, redirect resolution, prepared
  data lifetime and source discovery against the selected architecture.
  Plan any required Cook changes before enabling the new output by default.
  Retire detached Cook capture and prefix-only directory consumers.
- [ ] Rebuild incompatible products from authored inputs. Verify stale cache
  rejection, fresh reuse, generated cell references, shader and bulk closure,
  cancellation, rollback, Game loading and World Partition streaming.
- [ ] After the rehearsal and Game checks pass, switch Engine and Sandbox
  together with their readers and tooling. Verify the resulting assets and
  retire migration support only when its Stage 1 exit conditions hold.
- [ ] Update owning contracts and remove obsolete implementation assumptions
  from tests. Follow the [build](../Agents/BuildAndRun.md) and
  [test](../Agents/Testing.md) workflows for affected targets. Record final
  evidence for the selected format, migration outcome and remaining risks.

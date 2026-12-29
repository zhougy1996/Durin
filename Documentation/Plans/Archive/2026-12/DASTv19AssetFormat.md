# DAST v19 Asset Format Plan

Summary: Separate authored field ownership from cooked execution dependencies and replace the tracked v18 corpus in one verified transition.

Last reviewed: 2026-12-28

Status: Archived
Completed: 2026-12-28

## Current Status

Stage 0 passed on the unchanged v18 corpus at `2034313a3`. Stage 1
passed on `migration/dast-v19` from `1b495d0ac`. Stage 2 passed on the same
branch from `b5a5de834`. Stage 3 passed at `70bf75c33` on that branch.
Stage 4 passed on the cutover changes from `472fda44f`. All 54 assets and
four maps now use v19. The eight companions are unchanged. The codec
accepts v19 only. See [integration results](#integration-results).
The [loading plan](UE58PackageLoadingArchitecture.md#stage-dependencies)
owns scheduling. Its existing linker admission and component execution are
sufficient to develop, migrate and verify this format. No new scheduler is
a prerequisite.

## Goal

A bounded package header identifies the exports, their byte ranges and the
inputs needed to create or serialize them. An authored reader can discard
a removed reflected reference before loading its target. A native reader
can still consume its own field with the same spelling. Cook resolves the
work it can prove ahead of time. Both paths use the same object identity,
archive context, validation and publication rules.

Keep one DAST format identity and one supported revision for `.dasset` and
`.dmap`. Preserve the existing [version policy](../../../Runtime/ObjectSystem/Versioning.md#authored-package-policy)
and [raw bulk contract](../../../Runtime/ObjectSystem/BulkData.md#dast-authored-placement).
The release unit includes the production reader and writer, all consumers,
fixtures, content and documentation. No production v18 reader, fallback,
upgrade-on-load flag or permanent conversion tool survives the switch.

## UE 5.8 reference and Durin decisions

Checked local UE 5.8.0 CL 53629095 under `Engine/Source/Runtime/CoreUObject`.
Use the following symbols when checking another 5.8 revision. Match the
loading semantics. Durin keeps its package identity and wire encoding.

| UE reference | Durin decision |
| --- | --- |
| `Public/UObject/PackageFileSummary.h`, `FPackageFileSummary` | Keep a compact fixed summary with validated section bounds, counts, package flags and version information. Preserve cheap registry reads. |
| `Public/UObject/ObjectResource.h`, `FObjectExport` and `Private/UObject/Obj.cpp`, `SerializeScriptProperties` | Record an export's serial range and separate tagged reflected properties from native data. Preserve structured native fields so inspection and reference rewriting still work. |
| `Private/UObject/LinkerLoad.cpp`, `FLinkerLoad::Preload` | Decode an export through a bounded archive with the admitted versions and target. Object construction and serializer dispatch remain linker responsibilities. |
| `Public/Serialization/AsyncLoading2.h`, `FZenPackageSummary`, `FExportMapEntry`, `FExportBundleEntry`, `FDependencyBundleHeader` | Cook projects the same exports into indexed Create and Serialize prerequisites. Keep local object indices and exact external paths until a measured need for a package store exists. |
| `Private/Serialization/AsyncLoading2.cpp`, `ConditionalCreateExport` and `ConditionalSerializeExport` | Expose prerequisite facts to the loader. Only the loader manages runnable state, waits, cycle barriers, cancellation and publication. |

### One format transition

- **Summary and tables.** Keep names, registry data, custom versions, imports,
  exports, payloads and thumbnails. Add a directory for export ranges and
  dependency slices before values. Reuse existing indices and deterministic
  remapping. Keep the existing size limits unless the inventory proves a
  larger domain is needed. Derive section ends where possible.
- **Field ownership.** Capture origin at the archive field boundary while
  the reflected property or native descriptor is known. Give reflected
  tags and native fields distinct bounded regions per export. Keep field
  names, logical types, custom versions and nested ownership where needed.
  Preserve override provenance independently. Do not duplicate origin in
  a flag when the containing region already determines it. A native call
  delegating to a reflected property has one storage owner. Moving a field
  between owners requires an explicit migration. Unknown native layouts
  require a supported version rule or fail with export and field context.
- **Authored imports.** Derive use records from the existing capture walk.
  Retain enough owner, field and nested route information to apply the
  same current, deprecated, removed and incompatible decisions before
  payload decode. Reference import/export indices, never duplicate paths
  per use. Keep an edge if any surviving use requires it. Catalog hints
  cannot establish a requirement. Soft paths alone do not gate loading.
  Preserve existing weak reference and GC semantics.
- **Cooked prerequisites.** Resolve redirects, target filtering and schema
  decisions in Cook. Reuse the same directory and encode only required
  operations. An Outer must exist before its child is created. An identity reference
  needs its target created before serialization. Use Serialize-before-Serialize only
  for a proven value read. Require evidence of a constructor reading values
  before emitting Serialize-before-Create. A pointer alone cannot prove
  such a read. Guard unknown same-owner preload as today. Reject unsupported
  ordering before emitting cooked output. Do not serialize a task queue.
- **Integrity.** Cover table offsets, indices, dependencies and range digests
  with verified metadata. Preserve whole-image saved identity, content
  checks and generation revalidation. Verify each range before use and
  complete required integrity checks before publication. Keep the existing
  bulk descriptors, hashes, leases and thumbnail access. Add no second
  resource table unless range reading cannot locate required resources
  with the existing descriptors.

Keep authoring and cooked data as two projections of one logical model.
Do not add an IoStore container, a second object loader, new global IDs,
a general schema language or a second full serialization pass. Keep DDC,
texture and mesh payload versions independent. Exclude unrelated asset
resaves, schema cleanups and performance targets from this transition.

## Corpus and migration boundary

Verified at `2034313a3`. Recheck the digest before conversion.

| Root | Asset files | Maps | Raw bulk | Treatment |
| --- | ---: | ---: | ---: | --- |
| Engine/Content | 28 | 0 | 1 | Convert authored packages in their original mounts. |
| Engine/Plugins | 7 | 0 | 0 | Load owning plugins and preserve virtual paths. |
| Sandbox/Content | 10 | 4 | 6 | Convert assets and maps as one reference closure. |
| Engine/Tests/Data/Materials | 6 | 0 | 0 | Preserve test intent and cross-package references. |
| Engine/Tests/Native/EngineTests/Data/TextureCookedBaseState | 3 | 0 | 1 | Convert source-free Win64 fixtures offline. Preserve native PlatformData identities, TXPL bytes, mip ranges and external volume data. |
| Total | 54 | 4 | 8 | All 58 main files have v18 headers. |

Use the [single-baseline transition](../../../Runtime/ObjectSystem/Versioning.md#early-development-compatibility).
Keep the original revision and a verified input manifest until acceptance.
Work only on a staged copy. Regenerate ordinary derived Cook output from
source. External projects and untracked files are outside this migration.
External owners need a conversion from their original revision before
opening those projects with v19. Never overwrite an unknown or mixed corpus.

### Stage 0 evidence at `2034313a3`

The temporary `AssetPackageTests` case `DastAudit.Corpus` passed on
Win64-Debug-DurinEditor. It read all 58 mains with their actual companions
through `ReadPackage` and re-encoded them in memory with `WritePackage`.
Every main and companion matched byte for byte. The probe was removed.
This proves detached format integrity. Object construction and Game loads
remain later gates.

The 66 files total 8,704,182 bytes. All eight LFS SHA-256 IDs match disk.
For a portable inventory check, sort Git paths ordinally and hash the UTF-8
lines `<lowercase file SHA-256>  <Git path>\n` with two spaces and LF.
Expected SHA-256 is `d6e8556b43b077494a60d27d0ec844aa5963f591e29c260e5a1049656cb82c9f`.
Local per-file hashes and detached records are in `Build/stage0manifest.json`
and `Build/stage0result.txt`. Recompute from the pinned revision if absent.

- The 58 distinct paths under `/Engine/`, `/Game/`, `/Plugins/Water/`,
  `/NestedSurface/` and `/TexturedSurface/` resolve to 567 exports of
  85 classes. All 25 imports are used and resolve to 22 exact export paths.
  All 25 hard package entries agree with import packages. The only soft
  dependency, `/Plugins/Water/Materials/WaterZoneSurface`, also exists.
  The 982 non-null value references include 41 import occurrences.
  Import class strings are empty. Use exact paths and the declared field
  type for binding. Do not invent a class from a catalog hint.
- For object checks load Engine, AssetForgeBuiltins for import data, Water
  for water actors, components, waves and expressions, and Sandbox for
  `DPlayerPawnDefaults.Mesh`. Keep the two material fixture trees as
  independent test mounts. Their checked-in graphs are inputs. Do not
  regenerate them from test setup. Mount the three source-free textures
  under their own cooked Game root during Game validation.
- Compared declaring type and field names with generated reflection,
  CoreDObject `MathStructs.cpp`, Water and Sandbox declarations, native
  archive calls and removal history. The 2,181 top-level tags comprise
  2,174 current reflected fields, four retired reflected fields and three
  native fields. All 3,734 nested tags are reflected. Preserve the 1,981
  explicit and 200 forced top-level records as recorded, subject only to
  the four removals below. Never derive origin from provenance.

### Closed migration rules for this inventory

1. Preserve current reflected tags, sparse baselines, nested member types,
   map keys, array order, reference identities and overrides. In
   `PackageCapture.cpp` use `FFieldDeclaration::Property` versus the native
   descriptor at capture time. A call to Super or a version declaration
   creates no native field. A container does not transfer ownership to
   independently declared members.
2. Only for `/Engine/Models/{Box,Sphere,SplineBox}` and
   `/Game/Models/GrayboxPawn` with StaticMeshSource 2, omit the forced
   `Durin::DStaticMesh.NormalizedSize` F32 with bits `0x3fc00000`.
   Commit `a624c9762` removed this reflected property and its 1.5 default.
   Report four removals, leave authored geometry untouched and reject any
   mismatch. No runtime tombstone or redirect.
3. Only the cooked fixture paths `/Game/Texture2D`, `/Game/TextureCube`
   and `/Game/VolumeTexture` use native `PlatformData` BulkData owned by
   `Durin::DTexture2D`, `Durin::DTextureCube` and `Durin::DVolumeTexture`
   respectively. Preserve inline, inline and external storage respectively,
   TXPL 3 and the original version lists. Select these via the pinned input
   paths and hashes. All three have zero package flags. Never infer Cook
   from `CookGenerated`, missing editor fields or a name match.
4. Copy the 71 custom-version entries unchanged. MaterialGraph 12 (31),
   MaterialFunction 7 (8), MaterialInstance 7 (1), StaticMeshSource 2 (4)
   and CollisionResponse 2 (3) need no conversion. MaterialOutput 7 (8),
   8 (6) and 9 (10) retain their own read semantics. On PostProcess
   materials only, version 7 sets BeforeBloom and versions 7–8 clear
   bIsBlendable on load. Do not stamp 9 on untouched values. The package
   upgrade changes no independent serializer version.
5. Reject any other unmatched owner, type, version or input. Do not ship
   this allowlist. Fresh Cook also writes native `DStaticMesh.CollisionData`
   and `RenderData`, `DMaterialInterface.ProgramData` and
   `DMaterial.TypedParameters<TypeNumber>`. Preserve the native record
   descriptors including the Texture reference. Its class check needs
   identity only. PIE component sequences and transaction state are outside
   package capture.

### Stage 1 layout and dependency decisions

- Insert a u32 projection (0 authored, 1 cooked) followed by a u32
  absolute dependency offset immediately after flags and before hashes.
  Keep SavedHash and HeaderHash last. Validate both new fields.
  Follow the 136-byte summary with names,
  Registry including custom versions, imports, exports, dependencies,
  values, optional thumbnail directory and images. Keep external Bulk
  separate. End each section at the next present offset or file end.
- Extend each export row after flags with the class-default byte, u32
  dependency start relative to Dependencies, u32 value start relative to
  Values, u32 reflected byte count and a 128-bit digest of the complete
  export value range. Derive ends from the next row or section end.
  Bound the reflected prefix and native suffix independently. Each is a
  counted sorted tag stream with existing type and provenance encoding.
  Drop the redundant value export index. Replace PayloadHash in place
  with DirectoryHash over [ImportOffset, ValuesOffset). Verify it before
  using dependencies and verify each value range before decoding.
  Require monotonic coverage from zero, checked wide arithmetic,
  exact consumption and digest agreement. Preserve saved and Bulk checks.
- Keep the 16 MiB front matter, 1 GiB each for main and Bulk, 1 MiB per
  string, 1,048,575 entries per table or container and depth 64. Apply
  the table cap to total dependency records and the depth cap to routes.
- Authored slices contain counted uses from the capture walk. The row
  gives the source export. Store target package index, region, declaring
  type, field name, logical type and nested member or container route
  using existing name and type encoding. Distinguish key and value.
  Deduplicate identical requirements, keeping different owners separate.
  Reconcile against decoded references. One surviving use suffices.
- Cooked slices contain four counts followed by sorted unique target
  indices grouped by prerequisite and consumer (Create/Create,
  Create/Serialize, Serialize/Create, Serialize/Serialize). No authored
  routes in Cook. Derive Outer creation from the export row in both
  projections. Preserve the implicit Outer preload in
  `FPackageLinkerLoader::PreloadExport` before child serialization until
  its ordering can be proved redundant. Derive it once from Outer too.
  No audited package serializer requires an additional peer value edge.
  Keep guarded preload for unexpected reads. Do not generate speculative
  edges or require a new declaration API on every class.

## Implementation Stages

Execute in order. Stages 1–3 are preparation on an isolated migration branch
or worktree. Keep the shipping branch on v18 until the validated Stage 4
change lands. Use the existing [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows. Record revision, configuration,
fixture hashes, selected targets and results. Keep raw manifests and logs
under ignored Build storage or in CI artifacts. Reuse results only for
unchanged inputs.

### Stage 0: Freeze the corpus and resolve ownership

- [x] Inventory tracked main files and companions again. Check mounts,
  LFS materialization, package identities, hashes, external references,
  plugin classes, fixture generators and any source-free cooked data.
  Confirm the existing reader validates every complete closure.
- [x] Audit `PackageCapture.cpp`, native Serialize and SerializeCooked
  fields, structured containers, custom versions, implicit preload and
  Cook-only serializers. Identify native reads of peer values separately
  from references. Record exact owner and version mappings for ambiguous
  v18 tags. Missing reflection alone never proves native ownership.
- [x] Gate on zero unexplained files, unresolved field origins or silent
  losses. Decide the exact section layout and limits, what can be derived
  from capture, and which explicit rules are needed for historical fields.
  Stop on missing providers or bytes. Retain the original corpus unchanged.

### Stage 1: Prove the v19 reader and writer contract

- [x] CoreDObject owns `PackageFileSummary`, `PackageLinker`, `PackageCapture`,
  `PackageFormat` and `PackageReader`. Define one version constant, the
  directory and range validation, deterministic remapping and bounded
  payload reads. Expose a verified summary, export range and prerequisite
  view to both full inspection and loading. Keep source lifetime explicit.
- [x] Use a small authored and cooked round trip to prove the same export
  identity, property defaults, explicit overrides, native version context
  and exact references. Test aliases, empty exports, duplicate routes,
  mismatched use records, invalid indices, overlapping or truncated ranges,
  integer overflow, damaged payloads and unknown versions.
- [x] Gate on `PackageWriterContractTests`, `PackageLinkerContractTests`
  and `PackagePersistenceTests` for the changed contracts. Freeze the
  logical interface consumed by loading Stage 2. A consumer can enumerate
  dependencies without decoding unrelated values. No runtime version switch
  is needed to exercise the new code on the isolated branch.

The Stage 1 change was validated on Win64-Debug-DurinEditor with the
three targets above using generated in-memory and temporary packages.
The Engine consumer case `FPackageAssetTests.OrdinaryWriterEmitsPackageSummary`
also passed in `AssetPackageTests`. The tracked v18 texture fixture is no longer an input to the CoreDObject
thumbnail test. The test verifies its own Cook output. Keep the fixture
for the Stage 3 conversion and Stage 4 Game checks.

The interface for loading Stage 2 is frozen at
[ReadPackageDirectory](../../../../Engine/Source/Runtime/CoreDObject/Public/DObject/PackageFormat.h).
Supply the prefix through the start of Values and the physical sizes.
The result owns its tables and ranges. Export offsets are absolute.
Verify the exact source slice before use. Directory checks establish
structure and digests only. Full decoding reconciles routes with values,
validates Bulk coverage and checks saved identity before returning tables.

Top-level origin comes from the region. Nested struct tags use the high
bit of the provenance byte for native ownership and retain the independent
override value. Authored routes use one-based name indices, logical field
types and array or map sides. Repeated entries with the same target and
schema route share one record. Cook only accepts nonempty Create/Serialize
groups for now. Add other edges only with a demonstrated serializer need.
Derive Outer constraints from the export table. The loader still owns
policy and ordering. Stage 2 removed the old field inference.

### Stage 2: Integrate authored loading, tools and Cook

- [x] Engine applies reflection and native version rules once at admission.
  Bind the resulting imports through the current component loader and
  private graph preparation. Remove v18 native-candidate inference, including
  the test that permits one stored tag to change owners implicitly.
  Reject references absent from the admitted use records.
- [x] Migrate AssetRegistry discovery and cache invalidation, inspection,
  reference extraction and mutation, redirect fix-up, reload, package
  resources, Cook discovery, output verification and persistence. Search
  Engine and Sandbox consumers. Retain construct-free tooling.
- [x] Emit the cooked projection through the existing Cook path. Prove
  that the current conservative component passes satisfy all emitted edges
  or reject unsupported cases. No dependency on loading Stage 3. Cover
  cyclic identity references, impossible value cycles, shared live and
  removed uses, retired targets absent or corrupt, required missing targets
  and native reads of the same spelling. Test authored and Win64 Game
  projections with defaults, filtering, custom versions and redirects.
- [x] Gate on the same admission result in ordinary loads, private restore,
  inspection and Cook for equivalent inputs. Confirm stale v18 registry
  entries and derived outputs cannot be reused.

The reader verifies the directory against values before publishing tables.
Engine resolves field ownership from the tag and caches reflected bindings.
Only live imports enter component loading and private restore. Tooling uses
the same field resolution without constructing objects. Cook follows the
resulting reference edges and keeps explicit build dependencies separate.
Registry cache headers and individual entries require the current DAST
version. Cook state and serializer versions advanced to 9.

All nine targets passed on Win64-Debug-DurinEditor using generated packages
and temporary Cook outputs for Win64 Game. The run covered
`AssetPackageTests`, `AssetPackageReloadTests`, `PackageRegistryContractTests`,
`CookFunctionalTests`, `AssetCookTests`, `AssetBulkContainerTests`,
`PackageWriterContractTests`, `PackageLinkerContractTests` and
`PackagePersistenceTests`. The directory rejects Serialize/Serialize cycles
before scheduling. The shared-target case retained one live reference,
then skipped the corrupt target after both uses retired. All 66 input files
matched the Stage 0 inventory hash. Full builds and standalone Game checks
remain outside this run.

### Stage 3: Rehearse the offline conversion

- [x] Use the pinned v18 toolchain to extract verified logical records
  offline. Apply only the mappings reviewed in Stage 0. Feed the staged
  v19 writer without adding a v18 path to production. Avoid resaving through
  current defaults when that would change intent. Preserve unknown bytes
  only under an explicit reviewed rule. Otherwise stop and report the field.
- [x] Write to a separate destination, verify all output with the v19 reader,
  and compare package paths, export identities and Outers, class and object
  flags, tags, references, defaults, overrides, versions, thumbnails and
  bulk bytes. Require deterministic output on a repeated conversion.
- [x] Gate on one output per input, zero unexplained semantic differences,
  matching companion hashes, a fresh registry, restart and successful
  loads of converted assets and maps. Rehearse failure before replacement
  and recover using the original revision. If inputs changed, refresh the
  manifest and reconvert affected closures before cutover.

#### Rehearsal evidence

On Win64-Debug-DurinEditor the temporary `AssetPackageTests` probe used
the v18 summary, reader and writer from `2034313a3` in a test-only namespace
adapted to the current detached tables. Every v18 input round-tripped
byte for byte before conversion. The probe and old codec were removed.
The regular `AssetPackageTests` target passed again after removal.
No product code or tracked content changed.

Two independent runs of `DastOffline.Convert` produced identical files.
The 58 mains and eight unchanged companions total 8,737,013 bytes.
The Stage 0 inventory algorithm gives output SHA-256
`0221eb21690c372570186efc2599b86735c76ccb12b37a51462a3c453c34a030`.
The local results are in `Build/Stage3/output` and `Build/Stage3/manifest.json`.
Verify both input and output inventories again before Stage 4.

The v19 readback matched all 567 exports, imports, registry metadata,
71 custom versions, thumbnails and tagged values after the four approved
removals and three native PlatformData assignments. The comparison grouped
top-level fields by ownership and checked projection and package flags
separately from physical offsets and hashes. Re-encoding reproduced every
v19 byte. Each main failed verification after a one-byte corruption in
memory. Recovery into a separate directory from Git and the eight LFS
objects at the pinned revision reproduced all 66 originals.

In two fresh processes per case, `DastOffline.Load` scanned the five staged
mounts with full registry validation, checked physical paths and loaded all
55 authored packages including four maps. `DastOffline.Cooked` loaded the
three source-free textures under a separate Game mount with a fresh fixture
manifest. These checks cover package loading in the editor test host.
Stage 4 covers standalone Game and the repository switch.

### Stage 4: Switch the repository and retire v18

- [x] Land the v19-only reader, writer, projections, verified corpus and
  updated contracts together. Remove converter sources, v18 branches,
  obsolete metadata, generated intermediates and temporary fixtures from
  the landing change. Retain a generic unsupported-version test. Check
  that v18 inputs fail before construction or publication.
- [x] Start from a fresh process, rescan, load and resave representative
  changed and unchanged packages, open the four maps, and run a clean
  Cook and Win64 Game sync and async loads without editor data. Exercise
  source-free texture fixtures, material references and reload rollback.
  Verify the 58-file inventory or explain approved inventory changes.
- [x] Validate CoreDObject, AssetRegistry, Engine, editor tools and Sandbox
  consumers. Include the Stage 1 targets, `AssetPackageTests`,
  `AssetPackageReloadTests`, `CookFunctionalTests` and the cooked texture
  fixture cases. Expand to an all build only for unbounded ABI or build
  graph risk. Record the matched results once for both plans.
- [x] Update [versioning](../../../Runtime/ObjectSystem/Versioning.md),
  [asset packages](../../../Runtime/Assets/Packages/AssetPackages.md),
  [object loading](../../../Runtime/Assets/Packages/ObjectLoading.md),
  [package persistence](../../../Runtime/ObjectSystem/PackagePersistence.md)
  and fixture notes. Hand off v19 evidence to loading Stage 1 and the
  prerequisite view to loading Stage 3. If acceptance fails, keep the old
  revision intact or revert the complete release unit. Never mix revisions.

#### Integration results

Verified both inventories against Stage 3 before switching. The final
tracked inventory matches its output hash across 66 files. Temporary
checks ran in independent processes using disposable copies. No converter
or fixture generator remains. Win64 Debug results for the cutover tree
also satisfy [loading Stage 1](UE58PackageLoadingArchitecture.md#stage-1-give-the-linker-a-single-contract).

- Editor rescanned, saved and reloaded Box and DefaultMaterial after runtime
  restarts. Substituting the pinned v18 Box failed with UnsupportedVersion,
  left no resident package and retained the previous catalog revision.
  Loading and reference discovery now check fixed array dimensions against
  the logical type, including packed material constants.
- Passed Editor targets `AssetPackageTests`, `AssetPackageReloadTests`,
  `CookFunctionalTests`, `PackageRegistryContractTests`, `AssetCookTests`,
  `AssetBulkContainerTests`, `PackageWriterContractTests`,
  `PackageLinkerContractTests`, `PackagePersistenceTests`,
  `AssetRuntimeLifecycleTests`, `PrimaryAssetTests`, `TextureTests`,
  `EditorAssetWorkflowTests`, `AssetEditorFamilyTests` and
  `GameExportContractTests`. The Game preset passed `AssetPackageTests`,
  `AssetRuntimeLifecycleTests`, `PackageRegistryContractTests`,
  `AssetBulkContainerTests`, `PrimaryAssetTests` and `AssetCookTests`.
- A nonincremental Sandbox Cook selected all four levels and M_MetalRust.
  All 23 packages were captured with zero hits or reused bytes. Verified
  v19 cooked headers in both Cook and delivery. The Game test host with
  editor data disabled loaded NewLevel, GrayboxStage15 and GPUInstanceCulling64
  synchronously and WaterBodiesDemo and M_MetalRust asynchronously.
  The staged Sandbox executable opened GrayboxStage15, reached BeginPlay
  and exited normally after five ticks with an isolated user directory.

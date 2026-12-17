# Asset Registry Tags and Package Inspection Plan

Summary: Publish per-asset tags through DAST V16 and replace inspection payloads with Registry queries and direct Property Tag traversal.

Last reviewed: 2026-12-17

Status: Archived
Completed: 2026-12-17

## Current Status

Stages 13C-1 and 13C-2 established collection and V16 persistence on
1787b7e9d. Stage 13C-3 adds providers and Registry consumers on dffb0aeb9.
Stage 13C-4 migrates the workspace on cc58a178d. The single V16 reader
now handles authored and cooked packages. Stage 13A-1 adds direct Linker
reference extraction. Stage 13A-2 moves Cook dependency discovery to that
path. Stage 13A-3 moves reachability, rename and redirector fix-up to
`ReadAssetPackageReferences`. Stage 13B moves deletion, offline audits, resave
verification and resource preparation to validated Linker reads. Stage 13D removes
the inspection object and field projections, payload encoder, byte readers,
duplicate reference traversal and synthetic payload tests. Tests of saved
and cooked fields now inspect actual Linker Property Tags. All stages are
complete.

Stage 13D passed 1,356 tests across 14 native targets on Windows MSVC Debug
(eb0977a01 plus the changes in this commit). Two Content Browser symlink
tests skipped for lack of Windows privileges. Coverage included package
and reference queries, Cook, editor workflows, material, mesh, texture,
scene import, World and RoadWeaver integration. The editor all build,
DurinAssetTool, Sandbox, RoadWeaver, RoadWeaverEditor and both Debug Game
receipts passed. All 48 package checks passed. Both identity audits matched
13B byte for byte. Storage inventories matched after removing timings,
including 13 inline and 8 external entries. The source and test audit found
no remaining consumers of the removed APIs.

Stage 13B passed 595 tests across AssetPackageTests, ContentBrowserWorkflowTests,
EditorAssetWorkflowTests, CookFunctionalTests and AssetCookTests on Windows
MSVC Debug (52e4dc772 plus the changes in this commit). Two symlink tests
skipped for lack of Windows privileges. DurinAssetTool, both project editor
modules and both Debug Game receipts built. All 48 package checks passed.
Sandbox and RoadWeaver identity reports matched byte for byte. Storage
reports preserved all 13 inline and 8 external entries. Apart from timing,
only 40 false diagnostics for absent optional companions disappeared.

Stage 13A-3 passed 421 tests across AssetPackageTests, AssetReferenceStoreTests,
EditorAssetWorkflowTests, MaterialFunctionTests and CookFunctionalTests on
Windows MSVC Debug (a7db87a17 plus the changes in this commit). Coverage
includes file admission, mounted identity, fingerprints for empty results,
rewritten loaded and unloaded referencers, and a two-hop redirect chain
with a preserved map key route. DurinAssetTool, Sandbox and RoadWeaver built
for the editor and both Debug Game receipts passed.

Stage 13A-2 passed 397 tests across CookFunctionalTests, AssetCookTests,
AssetPackageTests and PrimaryAssetTests on Windows MSVC Debug
(67cc0f94b plus the changes in this commit). Coverage includes removed
and shared imports, nested fields, platform exclusions and projection reuse.
Both Debug Game receipts built. Default-root clean and incremental Cooks
for Sandbox and RoadWeaver matched the pre-change V16 baseline under
`Build/Stage13A2/Base`, with 10/10 and 31/32 incremental hits respectively.
All 42 packages, five bulk companions, shader libraries, Registry indexes
and Cook states matched byte for byte. Manifest differences were confined
to the checksum and the two JSON digests for changed target receipt and
Cook compatibility identities.

Stage 13A-1 passed all 277 AssetPackageTests on Windows MSVC Debug
(Win64-Debug-DurinEditor, d34a8fad2 plus the changes in this commit).
Saved-package comparisons cover import and export targets, redirectors,
editor-only arrays, nested struct routes, fixed arrays and canonical map
tokens. The caller supplies the full fingerprint so disk timestamps survive
and byte-backed reads retain their original identity. Tests also exercise
removed and incompatible fields by editing decoded tags.

The baseline under Build/Stage13C4/Original contains all 39 packages and
eight bulk companions. Explicit canonical resave scopes covered Engine
(12), Sandbox (14), Water (7) and RoadWeaver (3). The three cooked texture
fixtures were converted in place by replacing the management version marker
with the empty tag count and updating the version and header digest.
Independent checks compared identities, primary IDs, bundles, dependencies,
names, imports, exports, values, thumbnail data and bulk bytes against the
baseline. All matched. Fifteen assets have tags, including eleven textures
and eleven assets with import roles. The three Engine primitive meshes
retain empty hints, which do not contribute source references.

Stage 13C-4 passed the Windows MSVC Debug editor all build, both Game
receipts and 938 tests across PackageWriterContractTests,
PackageRegistryContractTests, AssetCookTests, AssetPackageTests,
AssetMetadataQueryTests, PrimaryAssetTests, CookFunctionalTests,
TextureTests, PackagePersistenceTests, EditorAssetWorkflowTests,
StaticMeshTests, MaterialPackageTests and TextureImportWorkflowTests.
The V16-only audits accepted Sandbox (33) and RoadWeaver (15) with no
resaves recommended. Clean and incremental Cooks passed with 10/10 and
31/32 hits. Manifest digests and Registry headers verified independently.
All 42 cooked packages and bulk companions matched 13C-3 byte for byte.

Stage 13C-3 validation on Windows MSVC Debug passed the editor all build,
both Game receipts and 720 tests across AssetImportDataTests,
EditorAssetWorkflowTests, TextureTests, AssetPackageTests, StaticMeshTests,
MaterialPackageTests and TextureImportWorkflowTests. Coverage includes 8192
source roles, shared hints and two exports in one package with the file
removed. The shipped source round trip compares stored source bytes apart
from Registry growth and verifies decoded content and identity. Audits
accepted all 48 packages. Clean and incremental Cooks passed with 10/10
and 31/32 hits. Manifest digests and Registry headers verified independently.
All 42 cooked packages and their bulk companions matched 13C-2 byte for byte.

Validation for 13C-1 and 13C-2 on Windows MSVC Debug included the editor all build and
703 passing tests across PackageWriterContractTests, PackageRegistryContractTests,
AssetCookTests, AssetPackageTests, AssetMetadataQueryTests, PrimaryAssetTests,
CookFunctionalTests, TextureTests, PackagePersistenceTests and
EditorAssetWorkflowTests. Compatibility audits accepted all 33 Sandbox and
15 RoadWeaver packages. Both Game receipts and clean and incremental Cooks
passed. Incremental hits matched Stage 12F at 10/10 and 31/32 respectively.
The RoadWeaver partition-world package /Game/Levels/L_RoadWalk was captured
again. Independent checks verified manifest digests, Registry headers and
all 42 V16 packages against Stage 12F. Only the version, header digest and
replacement of the management marker with the empty tag count differed.
Bulk companions matched byte for byte.

## Goal

Follow UE 5.8's per-object GetAssetRegistryTags and ordinary save semantics.
Keep one collection per captured asset and publish the same values through
the [package](../../../Runtime/Assets/Packages/AssetPackages.md) Registry and
saved metadata. Keep PrimaryAssetId and bundles typed. Do not introduce a
provider registry, a tag schema, a global cache or another property encoding.

## UE 5.8 Reference

CoreUObject's Private/UObject/SavePackage/SavePackageUtilities.cpp calls
GetAssetRegistryTags for each asset, sorts the keys, writes string pairs
and fills the saved FAssetData from that collection. Durin collects during
capture so asynchronous encoding needs no live object access. It filters
empty values before both outputs and sorts full UTF-8 keys for DAST.

Keep the context limited to AddTag. Defer UE's display metadata, caller
flags, shared tag storage and selective cooked tags until a consumer needs
them. Omit generic tags from Cook output and keep typed management data.

UE 5.8 CoreUObject's Obj.cpp defines SourceFileTagName as AssetImportData.
Like UTexture and UStaticMesh, the asset supplies this tag from its import
data. Durin stores only canonical roles and hints in compact JSON, leaving
hashes, labels and sizes on the import object. SourceFormat and SourceMips
describe authored data without synchronizing platform builds. The cube
details provider reads settings and source dimensions from the selected
asset. It no longer inspects cooked storage or caches file fingerprints.

## Implementation Stages

### Stage 13C-1: Collect per-asset Registry tags

- [x] Add a minimal AddTag context on DObject and FName-to-string
  TagsAndValues on top-level metadata and FAssetData. Ignore None, replace
  duplicate keys, and remove empty values. Test replacement and removal.
- [x] Collect a fresh map on the object thread for live queries, rename events
  and ordinary capture. Keep worker encoding independent of live objects.
  Do not collect generic tags during Cook.

### Stage 13C-2: Persist tags in DAST V16 and filter Cook output

- [x] Keep the 108-byte summary. Write sorted full key strings and values in
  each Registry entry. Share bounded serialization with the disposable
  Registry cache. Drop the redundant management version from V16. Temporarily
  accept V15's management marker and empty tag map until 13C-4 so tracked
  assets remain usable. All new saves write V16.
- [x] Verify deterministic bytes, malformed inputs, multi-asset isolation,
  bounded reads, saved metadata and cache round trips. Strip generic tags
  from Cook including byte inputs. Cover opaque and reused output paths.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Build editor all and both Game
  receipts for the DObject vtable and shared data layout changes. Exercise
  save, Registry, metadata, Cook and both projects before handoff.

### Stage 13C-3: Supply and consume editor tags

- [x] After 13C-2, expose texture dimensions, format, layout and useful
  details from existing state. Collect AssetImportData for imported assets.
  Bound multi-source data without silently truncating the source index.
- [x] Move SourceReferenceIndex and TextureCubeDetails to per-asset Registry
  queries. Preserve multi-export identity, disk versus live semantics and
  lossless source lookup. Remove inspection-only budgets once unused.
  Keep physical storage queries separate.

### Stage 13C-4: Migrate the corpus and retire V15

- [x] After providers land, preserve a baseline, load and resave authored
  assets with tags, regenerate cooked fixtures, and verify identities,
  references, import information, thumbnails, values and bulk bytes.
- [x] Remove the temporary V15 reader and migration-only code. Verify scans,
  cache hits, saves and clean and incremental Cooks for both projects.

### Stage 13A-1: Traverse Property Tags for references

- [x] After 13C, extract precise references directly from validated Linker
  tables in Engine. Reuse load schema resolution and canonical map tokens.
  Preserve import and export semantics, redirectors and editor-only propagation.
- [x] Compare ordered edges with inspection on saved packages. Cover nested
  routes, removed fields and incompatible schemas without hand-built field bytes.

### Stage 13A-2: Migrate Cook dependency discovery

- [x] Use 13A-1 in Cook. Reconcile removed imports with surviving references
  to the same package. Preserve object exclusions and editor-only filtering.
  Retain only required identities, versions, dependencies and bulk metadata.
- [x] Verify removed and shared targets, then compare clean and incremental
  Cooks for Sandbox and RoadWeaver against the V16 baseline.

### Stage 13A-3: Migrate precise reference consumers

- [x] Expose package-based reference queries while keeping Linker traversal
  private. Migrate reachability, rename and redirector fix-up. Verify routes,
  redirect chains and rewritten references in editor workflow tests.

### Stage 13B: Migrate remaining inspection consumers

- [x] Reuse 13A traversal for deletion and offline tools. Read bulk placement
  and content identity from validated values. Verify inline, external and
  resource-backed reads. Avoid retaining complete property trees across Cook.

### Stage 13D: Remove the inspection payload format

- [x] Delete obsolete field and object projections, payload codecs and their
  synthetic tests once all consumers are migrated. Retain only required
  inspection APIs. Validate affected editor and game consumers, audit both
  projects and document the resulting contracts.

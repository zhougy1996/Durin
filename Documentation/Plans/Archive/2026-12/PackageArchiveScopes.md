# Package Archive Scope Simplification Plan

Summary: Replace byte reconstruction in object serialization with typed structured slots and a single package value stack.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

Stages 0–6 are complete. Stages 0–2 shipped in `0725cc05da` and Stages
3–4 in `dd83224ae8`. Stages 5–6 use the same `FStructuredArchive::FRecord&`
for both virtual entries, reflected traversal and nested native records.
The reference keeps a single lexical owner of each scope. Core provides
forward-declared reference slots. CoreDObject supplies the reference
policies and typed field declarations. Engine retains linker load bindings
and concrete Bulk payloads. The byte reconstruction, logical read hooks,
container capture interface and pending selection are gone.

Validation used the Stage 5–6 working tree on `9953a02365` with Windows
MSVC and managed Ninja 1.13.2. That base includes the independent repair
to the stale mesh import test that blocked native compilation. Both
Win64-Debug-DurinEditor and Win64-Debug-DurinGame passed `build all`.
Editor `test all` passed all 136 ordinary targets. The separate scene
reader passed against both a pre-migration writer and a fresh writer.
Twelve other cases skipped due to symlink privileges, a mixed-DPI
display requirement and an optional browser diagnostic environment.
Engine, plugins, Sandbox and tests have no old object entry signatures.

Without numeric bulk transfer, the same CoreObjectTests, AssetPackageTests
and PackagePersistenceTests assertions passed, including expected Map and
Array bytes, limits, malformed reads and publication failures. Temporary
probes reproduced the Stage 0 low XXH3 digests in Delta, Complete and Cook
order (`20afab7b2100ed53`, `f068dbf58a463d4a`, `4671e42e6fcb1ce6`).
Each had three directory edges and the same 300 KiB companion
(`f354c96b931f3489`). The four-frame stack measured 760 bytes with no
spill for either earlier workload. Debug batch medians were 134 and 44 ms
with probes enabled. No Release speedup is claimed. Probe removal restored
the exact source hashes used for the full suite. All three targets passed
again with normal packed transfer.

### Earlier measurements

Fields now own their logical type in one frame. Element frames copy the
immediate descriptor and share its child nodes. The archive chain supplies
failure routes. Filtered roots no longer open a scope. Reflected fixed Bool
arrays previously lost their dimension during linker type conversion.
They now reload with the declared dimension and Bool element type.

Temporary probes on Windows MSVC Win64-Debug-DurinEditor compared 256
sibling native scalar fields and a 32 by 32 nested native numeric array.
The original two stacks requested 5 allocations (352 bytes) and 7 (1,072
bytes) respectively. The single vector prototype requested 1,168 bytes
for the nested case. Borrowing element types via a variant raised that
to 1,312. Following UE 5.8 structured archive storage, the Stage 2 inline
array uses 792 bytes inside the archive for four slots and bookkeeping.
Neither workload spilled to the heap. A 16-level test covers growth.
Median elapsed milliseconds for five batches of 20 Complete captures
went from 160 to 218 and 26 to 47 respectively. Shared host load varied
across runs. These Debug observations establish no throughput improvement.
Use a matched Release comparison before drawing performance conclusions.

All three main digests and the Bulk digest matched [single-pass capture](PackageCaptureSinglePass.md).
Each directory retained three dependency edges. After probe removal, the
same preset with Ninja 1.13.2 passed all 739 cases in PackagePersistenceTests,
CoreObjectTests, AssetPackageTests, CookFunctionalTests,
PackageWriterContractTests and AssetPackageReloadTests. These were the pre-migration results.

## Goal

Use structured values where type and shape are known. Transfer scalar,
text, GUID and container values through the same typed protocol in both
directions. Preserve the [package format](../../../Runtime/ObjectSystem/PackagePersistence.md),
one live serialization per retained export, detached publication and the
[object serialization semantics](../../../Runtime/ObjectSystem/Serialization.md).

## Design decisions

UE 5.8 separates the slot API (`StructuredArchiveSlots.h`) from formatting.
`StructuredArchive.cpp::SetScope` unwinds structured formatters. Builds
without text archive support omit the scope machinery. Binary record and
field operations in `BinaryArchiveFormatter.h` carry no field headers.
UE's versioned property walk owns tags and defaults. Its reflected Map
uses entries with typed keys and values (`PropertyMap.cpp`), while the
general structured Map API takes string names. Durin needs typed entries.

- **Core** owns `FStructuredArchive`, lightweight record, slot and array
  handles, a typed `FStructuredArchiveFormatter` interface and the binary
  formatter over `FArchive`. A slot represents one logical value. A record selects
  fields and a container supplies its count once and advances in order.
  Keep binary payload codecs, transfer limits, versions and sticky errors.
  Keep reference types forward-declared. Leave reflection metadata, DAST and Delta outside
  Core. Defer text formatters, attributes, streams and string-key Maps.
- **CoreDObject** binds typed native declarations and reflected fields to Core
  records. Slots dispatch references through object policies. Bulk uses
  the active archive and its storage context. One active property
  chain supplies selectors, diagnostics and sibling identity. Object
  policies run before opening a field. Package save owns default pairing,
  sparse tags and detached output. `FExportWriter` keeps reachability,
  scheduling and imports.
- **Engine** reads slots from existing linker values. Keep schema bindings,
  conversions, preload, missing fields, override restoration and final
  consumption checks here. A missing field leaves the destination alone.
  Retain the lifetime of asynchronous export reads through `FinishExport`.
- **One owner per check.** Use scoped entry and exit with explicit failure
  before publication. Slot consumption and container shape belong to the
  structured operation. Backends own their open output or input positions,
  ranges and storage checks. Reuse those positions for validation. Avoid
  a parallel scope stack, frame references across growth, a schema replay
  or a second persistent tree. Packed transfer completes the same operation
  as visiting its individual elements. Keep raw bytes inside explicitly
  bounded byte values and independent binary codecs.

## Implementation Stages

### Stage 0: Characterize scope lifetime and output

- [x] Audit field, path and filter callbacks in Engine and Sandbox. Reuse
  existing coverage for temporary native declarations, duplicate siblings,
  nested paths, counts, limits and filtered fields. Add missing behavioral
  coverage for successful deep nesting followed by sibling writes and a
  second export, plus failure without replacement of prior output.
- [x] Check scalar Bool versus U8 and fixed-array Bool against the loader.
  Record any pre-existing unsupported shape before changing type handling.
  Compare Delta, Complete and Cook bytes, Bulk and dependencies with the
  previous fixtures. Measure allocations and capture time on repeated small
  fields and nested containers using temporary probes. Keep implementation
  details out of permanent tests.

### Stage 1: Own the active logical type in one frame

- [x] After Stage 0 consume the borrowed field view in `OnEnterField`.
  Materialize once, move the logical type into the frame, use the local
  name and owner when opening a tag and retain only the flags still needed.
  Delete `FFieldDeclaration`, `OpenFields` and their paired pop. A native
  field is still a field even when the reflected property is absent.
- [x] Use a movable inline array of value frames. Initially take element types
  by value from the parent, including nested container parameters. Never
  retain a pointer into a movable frame or a temporary declaration. Use
  parent values before insertion or reacquire by index. Check growth and
  nested element costs against Stage 0. Avoid copying recursive types per
  element if measurements show material overhead.
- [x] Derive field routes on failure from active property segments before
  unwind. Preserve the first failure and explicit schema diagnostics.
  Check entry failures where the chain already includes the attempted
  field. Keep the payload path budget separate from formatted diagnostics.

### Stage 2: Consolidate value entry and completion

- [x] With one stack, validate depth before allocating a tag or element.
  Share the depth rule with packed writes that bypass element callbacks.
  Let field entry open tags and element entry select a child or packed
  slot. Centralize count initialization, shape completion and one pop.
  Keep exactly-once scalar writes, GUID width, text length, fixed counts,
  alternating Map sides and packed layout bounds.
- [x] Propagate reflected EditorOnly ancestry at entry and remove the
  reference-time stack scan. Replace suppression counting with a filtered
  root boundary using the active chain at leave. Exercise nested native
  filters followed by an included sibling. Keep filtered subtrees separate
  from omitted Delta values that must visit references or validate Bulk.
- [x] Check the same limit and malformed-input outcomes on fast and
  ordinary paths. Confirm that a failed entry cannot close its parent,
  publish partial output or overwrite the first diagnostic.

### Stage 3: Narrow Delta state to its lifetime

- [x] After Stage 2 make selection return a local decision for exclusion,
  visiting without output or emitting a tag. Preserve Forced intent in
  Complete and Delta, Cook filtering, save replacements, paired defaults
  and one decision for a fixed array. Exclusion opens no slot. An omitted
  hard reference or Bulk value may still require a visit.
- [x] Consume provenance on entry. Keep only child defaults, override
  intent and a close rule for retained tags, empty patches or actual
  required descendants. Attach the soft dependency checkpoint to the
  conditional rule. Keep the existing private handoff only until Stage 5.
  Avoid adding a new public selection callback to remove it early.
- [x] Verify equal containers with a soft path and an empty nested array
  of required fields, then a populated counterpart. Cover soft dependency
  rollback, retained hard imports, invalid Bulk, changed defaults, Forced
  reload and fixed-array replacements. Run PackagePersistenceTests and
  AssetPackageTests and compare Stage 0 fixtures.

### Stage 4: Introduce Core structured slots and retire obsolete Map hooks

- [x] After Stage 3 add a typed Core surface for records, optional fields,
  arrays, scalars, bounded strings, names, GUIDs and bytes. Use the existing
  archive context for direction, errors, versions and limits. Implement
  `FBinaryArchiveFormatter` with the canonical byte codecs. Preserve count
  widths, framing and little-endian values. Keep field names out of
  positional bytes. Verify both directions against existing byte fixtures
  in CoreUtilityTests, including truncation, invalid counts and empty values.
- [x] Audit native Map writers and remove the unused virtual
  `OnCanonicalMapKey` and its package override. Keep the actual token
  delivery used by visitors and load restoration, unique keys, typed
  key/value order and [container override boundaries](../../../Runtime/ObjectSystem/PropertyOverrides.md).
  The stale missing-token comment was removed in Stage 2.
- [x] Run the shared interface gate below for the virtual slot removal.
  Confirm the new Core surface builds without any CoreDObject dependency.
  Record results before migrating the reflected walk.

### Stage 5: Route the reflected walk through typed save and load slots

- [x] After Stage 4 bind the existing object traversal to one root record.
  Open each reflected field with its resolved value and selection in one
  call. Delete `Pending`. Preserve the owner and type of an empty field,
  the element-zero decision, later fixed-array substitutions and the
  distinction between native U8 booleans and reflected Bool.
- [x] Switch both directions of `SerializePropertyValue` together. Save
  through a CoreDObject package formatter directly into tags and values.
  Load through an Engine formatter from the same shapes using existing
  bindings. Use one fixed-array field and typed Map entry pairs with
  canonical key ordering. Keep Map selectors transient. Preserve type
  defaults, intrinsic layouts, signed zero, enum widths, references,
  Bulk and transactional commit on successful reads.
- [x] Put packed numeric arrays and maps behind a typed bulk operation
  with an ordinary element fallback. Build unique keys once. Retire
  `IContainerCapture` and its dynamic casts. Compare packed and ordinary
  paths for identical output, limits and failure behavior. Verify object
  memory archives, Duplicate, transaction schema and byte ranges, AssetTools
  redirect discovery and World Partition reference collection.
- [x] Validate the paired package paths and non-package consumers. Retain
  a single public object entry until its atomic replacement in Stage 6.
  Add no alternate serializer overload, replay or adapter for old callers.

### Stage 6: Replace object entry points and delete the old protocol

- [x] After Stage 5 switch `DObject::Serialize` and `SerializeCooked` to
  the object record in one change across Engine, plugins, Sandbox and
  tests. Retain cooked dispatch, one superclass walk, validation, custom
  versions and preload access. Migrate material parameter records,
  material, texture and mesh Bulk fields and native test serializers.
  Migrate Level Editor selection's transaction-only sequence explicitly.
  Keep independent payload serialization on `FArchive`. Audit custom
  Struct operations and preserve their purpose restrictions.
- [x] Delete old object field and path entry helpers, superseded virtual
  callbacks, package primitive byte reconstruction, logical read hooks
  and obsolete capability switches after migrating all callers. Remove
  any remaining native-only route from Stage 5. Preserve raw payload
  support for Bytes. Keep object reference policies and path diagnostics.
  No compatibility overloads or implicit conversions back to byte streams.
- [x] Replace tests tied to callback order, cursor layout and obsolete
  symbols with byte, reload, dependency, malformed-input and publication
  checks. Update the owning contracts alongside each implemented change.
  Run the shared interface gate and compare Stage 0 fixtures, dependency
  edges and allocations. Measure matched Release captures before claiming
  a speedup. Record the tested revision, coverage and any remaining skips.

## Shared interface gate

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Recheck all projects in `Durin.dworkspace`. Virtual changes
in archive or object headers require `build all` for downstream modules
and plugins. Include the Game preset for changes to cooked object entry
points that compile differently without editor data. Cover CoreUtilityTests,
CoreObjectTests, CoreTransactionContractTests, PackagePersistenceTests,
AssetPackageTests, CookFunctionalTests, PackageWriterContractTests and
AssetPackageReloadTests. Include affected editor, material, texture, mesh
and world consumers. Use `test all` when the shared object entry change
prevents bounding native test consumers. Reuse evidence for unchanged
inputs. Check the original main and Bulk digests, load old fixtures,
test invalid and truncated input, and verify failures preserve prior output.

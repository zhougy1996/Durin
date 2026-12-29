# Archive Formatter Composition Plan

Summary: Separate object archive policy from positional bytes and tagged package values while keeping a single structured object entry.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

Stages 0–4 are complete. Stages 0–2 landed in `e53459d55`. Engine, plugins,
Sandbox and native tests use explicit formatter bindings. The object archive
owns policy and reference handling. Binary roots include property
snapshots and partial transaction captures. Tagged readers and writers
reject undeclared and optional positional fields. Export validation
retains its cursor and object scope after the local record closes.

### Verification for Stages 3–4

Native and reflected fields share selection and scoped slots. Map sides
use the same binding and borrow the structured row index. Tagged output
owns the storage layout. Export input retains the cursor for finalization.
Removed positional fallbacks for tagged fields, unused formatter callbacks,
the transaction availability stack, reference capability flags, memory
aliases and the unrestricted slot callback.

- With the two numeric formatter overrides temporarily disabled, all 782
  cases in CoreUtilityTests, CoreObjectTests, CoreTransactionContractTests,
  PackagePersistenceTests and AssetPackageTests passed. The same targets
  passed with the overrides enabled, including exact mixed-width Map and
  signed Array bytes, duplicate keys, limits and malformed consumption.
  Both paths reproduced the three main digests, companion digest and edge
  counts recorded below.
- Win64 Debug Editor and Game passed `build all`. Editor `test all`
  passed all 136 ordinary targets. The separate scene reader passed on
  pre-migration packages. Ten symlink cases, a mixed-DPI case and the
  optional browser CSV case skipped for environment requirements.
- The full run used the implementation in this change with one temporary
  digest print in PackagePersistenceTests. The other 17 changed source
  files matched their tested hashes after removal. All 65 package
  persistence cases passed again without the probe.

### Verification for Stages 0–2

- The [prior migration](PackageArchiveScopes.md) supplied the baseline
  at `5d089238d9`. The two capture orders still agree. Temporary probes
  reproduced the low XXH3 digests for Delta (`20afab7b2100ed53`), Complete
  (`f068dbf58a463d4a`) and Cook (`4671e42e6fcb1ce6`). Each had three
  directory edges and the same 300 KiB companion (`f354c96b931f3489`).
  All 65 package persistence tests passed again after probe removal.
- A binary reference writer emitted `01 02 03` followed by the direct
  soft-path encoding. Its targets were the original object, null and
  the same object through a weak pointer. The plain reader failed at
  offset zero without replacing values. Duplicate and transaction tests
  preserved remapping and weak generations. Growing reflected Text to
  200 bytes changed only Text. Editing RawNative changed only native
  data. Overlapping transaction ranges still failed comparison.
- Editor `test all` passed all 136 ordinary targets. The separate scene
  reader passed against the pre-change SceneImportTests writer. Twelve
  other cases skipped for symlink privileges, mixed DPI or the optional
  browser diagnostic CSV. Both Win64 Debug Editor and Game passed
  `build all`.

## Goal

Keep `Serialize(FStructuredArchive::FRecord&)` and `SerializeCooked` as the
object protocol. Compose the formatter at the operation boundary. Preserve
[serialization semantics](../../../Runtime/ObjectSystem/Serialization.md),
[package bytes and publication](../../../Runtime/ObjectSystem/PackagePersistence.md)
and [load behavior](../../../Runtime/Assets/Packages/AssetPackages.md). Delete
superseded interfaces as callers migrate.

### Evidence and decisions at `5d089238d9`

- UE 5.8 Core's `Serialization/StructuredArchive.h` borrows a formatter.
  `Serialization/Formatters/BinaryArchiveFormatter.h` is final, borrows
  `FArchive&` and forwards scalar and reference values through that archive.
  CoreUObject's `FArchiveUObject` specializes reference behavior.
  `SavePackage2.cpp` installs a formatter over the linker and `LinkerLoad.cpp`
  constructs one over the load archive. UE also has adapters and direct
  archive calls for legacy serializers. Durin keeps its single record entry.
- Durin's `DObject/Archive.h` makes the archive its own binary formatter.
  A separately constructed binary formatter rejects even references the
  underlying archive supports. Package classes inherit positional behavior
  for operations they do not override, including optional presence flags.
  Durin captures detached tagged values before encoding file bytes. Both
  package directions need their own explicit logical formatters.
- `VisitField` and the reflected walk currently open object state before
  entering a Core slot. Direct record entry bypasses that state. In
  `AssetPackageLoadArchive.cpp`, scalar and array reads assume a current
  scope. An undeclared field can reach an empty stack or use a parent.
  Core skips formatter leave hooks on error. Keep unconditional lexical
  cleanup separate from successful consumption checks.
- Core owns direction, versions, target, limits, preload, byte I/O and
  the first failure on one `FArchive`. Keep `FArchiveState` as configuration.
  Add no parallel context, formatter registry, per-field allocation or
  implicit conversion to a stream. `FStructuredArchive` owns slot lifetime,
  active identity and logical element count.
- CoreDObject's `FObjectArchive : public FArchive` owns object scopes,
  property paths, sibling identities, selection and substitution policies,
  reference semantics, validation causes and restoration intent. Keep
  transaction ranges and discovery observations here. Core sees only
  forward declarations for references. Keep reflection, Delta, canonical
  Map tokens and linker types outside Core.
- Each package operation owns its context and value storage. The save
  formatter owns typed output into tags and packed ranges. The load
  formatter owns typed input from bound values. Keep one set of positions
  per export. The formatter borrows the archive and export storage for
  the call. The archive never points back to an active formatter.
  Keep graph scheduling in `FExportWriter`, schema and preload in Engine,
  and physical encoding in the existing package writer.

## Implementation Stages

### Stage 0: Characterize the boundaries and guard invalid entry

- [x] Audit all archive subclasses, structured roots, direct slot calls,
  reference overrides and custom Struct and Bulk codecs in the projects
  declared by `Durin.dworkspace`. Include snapshots and transaction paths
  that bypass `SerializeObject`.
- [x] Guard direct package reads and writes without a declared value.
  Test a plain field, optional field, wrong nested shape and incomplete
  array. Require sticky failure, an unchanged destination where staged,
  balanced unwind and preservation of prior published data. Avoid executing
  an unchecked empty-stack access in a test.
- [x] Record representative object memory bytes and reference identities,
  transaction ranges, package and Bulk digests, dependencies, and a
  pre-change load fixture. Reuse earlier measurements where applicable.

### Stage 1: Forward reference slots through the underlying archive

- [x] After Stage 0 move hard, weak and soft reference dispatch declarations
  to Core's `FArchive` using incomplete types. Default to explicit unsupported
  failures without changing input. Keep concrete object behavior in
  CoreDObject and the existing derived archives.
- [x] Have the binary formatter delegate all three operations. Remove the
  self-formatter reference shims. Exercise an independently wrapped
  reference-capable archive and a plain byte archive. Verify nulls, weak
  identities, soft paths, Duplicate remapping and transaction retention.

### Stage 2: Remove formatter inheritance and bind structured roots

- [x] After Stage 1 make `FBinaryArchiveFormatter` final. Replace the private
  base, self-reference constructor, `using FArchive::Serialize` workaround
  and `GetFormatter()` with scoped composition. Construct positional
  formatters locally for binary object operations, property snapshots,
  transaction capture and restore, Duplicate, discovery and PIE.
- [x] In the same change introduce final package save and load formatters
  deriving directly from `FStructuredArchiveFormatter`. Move the existing
  typed overrides with their storage access. Explicitly handle or reject
  every operation, including optional fields and bounded bytes. Keep the
  initial field selection and value scopes intact until Stage 3.
- [x] Use a single root dispatcher taking the formatter and object. Derive
  direction and Cook dispatch from its underlying archive. Give each call
  one lexical record. Do not accept an independently supplied archive and
  formatter pair. Keep `FPackageExportRead` alive through `FinishExport`,
  including the object scope, cursor, restore state and first failure.
  End local slots before consumption validation. Exercise nested preload,
  cancellation and failures between value transfer and finalization.

### Stage 3: Unify declared field and element traversal

- [x] After Stage 2 share one CoreDObject field operation between native
  and reflected declarations. Resolve policy before opening storage.
  Carry owner, name, declared type and source together, including empty
  containers. Preserve fixed element zero and subsequent substitutions.
  Avoid per-element context casts and a pending declaration handoff.
- [x] Use a scoped child-slot operation for a field already opened by
  object policy. Keep ordinary Core named entry for positional records.
  Tagged formatters reject unbound name-only entry before touching storage.
  Route synthetic Map key and value children through the declared path.
  Keep missing input distinct from an empty value. Remove redundant
  availability queries and matching scope callbacks as their owners move.
- [x] Derive element indices from the structured traversal. Keep typed
  Map pairs, transient selectors and one canonical sort. Fixed arrays
  currently skip formatter entry but call `LeaveArray`. Give fixed
  arrays symmetric lifetime without a stored count. Unwind paths on
  exceptions and errors even when successful close validation is skipped.

### Stage 4: Isolate package storage and retire redundant escape routes

- [x] After Stage 3 keep sparse selection, defaults, provenance, reference
  scheduling and dependency rollback with capture policy. Keep tag
  construction, primitive representation, container layout and packed
  transfer with the save formatter. Move the numeric fast path off the
  general object archive. Offer the formatter a bounded numeric range or
  ordered rows without copying the Map or exposing reflection to Core.
  Require identical bytes and rejection behavior with bulk transfer disabled.
- [x] Keep schema binding, conversion, reference resolution and restoration
  policy in Engine. Keep intrinsic components, enum widths, Bool versus U8,
  bounds, opaque byte consumption and stored positions in the load formatter.
  Share each export's input state with final consumption validation.
- [x] Replace unrestricted `SerializeWith` uses with explicit byte, blob,
  Bulk and purpose-limited custom codec operations. Resolve raw pointer
  policy before creating a field slot. Preserve authored rejection and
  container cardinality. Keep opaque Bytes framing and independent payload
  codecs. Audit every caller before deleting unused capability switches,
  casts, adapter helpers and implementation-specific tests.
- [x] Update owning contracts, compare the Stage 0 fixtures, load prior
  packages and run the shared interface gate. Record evidence and skips.
  Claim a throughput improvement only with matched Release measurements.

## Shared interface gate

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. During migration cover CoreUtilityTests, CoreObjectTests,
CoreTransactionContractTests, PackagePersistenceTests, AssetPackageTests,
CookFunctionalTests, PackageWriterContractTests and AssetPackageReloadTests.
Include AssetTools redirects, World Partition collection, editor selection,
material, mesh, texture and cross-process scene reload.

The shared archive vtable and public headers affect plugins and independent
object consumers. Validate final Editor and Game builds of `all` and the
ordinary Editor `test all` selection. Check both package directions and
non-package visitors. Reuse valid unchanged evidence. Do not retain tests
for private inheritance, callback order or internal cursor layout.

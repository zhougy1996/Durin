# UE-Style Tagged Property Serialization Plan

Summary: Move package delta decisions into reflected property traversal, separate harvesting from export writing and retire the standalone logical planner while preserving DAST v18.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

Stage 0 is complete. Source and test inventory at `9204bd463` covers the
`Engine` and `Sandbox` source and test roots declared by `Durin.dworkspace`.
Stages 1–4 and the capture performance comparison are complete.
The inventory below describes the original
revision. The current decision limits durable override intent to reflected
properties. UE 5.8.4 `OverridableManager.cpp` lines 346–396 and
`OverriddenPropertySet.cpp` lines 1824–1840 operate on property visitor
paths. `Obj.cpp` separately writes conditional native values. Following this
boundary removes the proposed shape-only replay for native override paths.
Older packages retain complete native values without restoring native-only Forced
intent. Harvest/write stability remains a package concern.

### Stage 1 evidence

Validated the Stage 1 source and test changes on `eeb0a2e7e` in the macOS
arm64 Debug DurinEditor preset. All 29 selected native targets passed, including
the property, persistence, restoration, transaction, duplication, editor, cook,
material and Sandbox consumers. The local report is
`Build/OverrideStage1Final.xml`. The selection covers the targets under
Acceptance and evidence plus the dependent asset, editor and gameplay suites.

The override tests now assert live route results, canonical container boundaries,
atomic rejection and copy/PIE behavior. Package fixtures exercise conditional
native fields, historical Forced native data, equal external dependencies and
required descendants under equal parents. There are 22 remaining direct planner
calls in reflection tests, down from 32 across both suites. At this checkpoint
the package planner still captured values in every save mode.

### Stage 2 evidence

The Stage 2 changes on `31efd9eae` follow the separation in UE 5.8.4
`SavePackage2.cpp` lines 393 and 2786. `FSavePackageContext::Capture` owns
the only mode decision. Harvest records the graph, bulk descriptors, imports,
versions and flat schema evidence. After cooked pruning it rebuilds these facts
for the survivors. The export archive uses canonical indices and fills detached
linker values directly. The package boundary checks ordered scope and reference
events, including canonical Map keys. Delta matches named fields against its
ordered plan by identity. Only Delta still captures logical values and pairs
defaults. Fourteen direct Delta builder calls remain in reflection tests.

The macOS arm64 Debug DurinEditor run passed all 29 selected native targets
listed in `Build/PackageStage2.xml`. The selection matches Stage 1 and includes
the component mutation and Sandbox consumers. New behavior checks cover
Complete reload with an uninitialized CDO, unavailable struct defaults, real
authored intent versus cooked provenance, malformed and changing containers,
path and depth bounds and preservation of previously published output. Existing
tests cover cooked reachability, filtered and substituted fields, cyclic and
external references, versions, inline and external bulk and DAST v18 reloads.
The final historical fixture comparison,
allocation and timing measurements and Core ABI validation remain open.
No timing improvement is claimed.

### Stage 3 evidence

The Stage 3 changes on `ce435432b` follow UE 5.8.4 `Obj.cpp` lines 2031–2094
and `Class.cpp` lines 1992–2073. The existing `SerializeReflectedFields`
save-value callback resolves eligibility and compares the paired property
before opening its tag. The production switch moved forward from Stage 4 to
exercise this path with real saves and reloads without a second writer.
No production consumer calls `BuildDefaultDeltaPlan`. Nine calls remain in
one reflection test. Stage 4 owns that final migration and removal of the
standalone implementation, diagnostics and unused Core hooks.

The selected graph drives default creation and scoped template correspondence.
Harvest records required descendants and reference and bulk validation needs.
Ordinary structs compare children once and discard empty patches. Explicit
replacement, required values and Map keys stay complete. The package writer
borrows registered type defaults for eligible elements. Identity uses shared
property operations with persisted name spelling and canonical Map keys.
A reload test exposed copied weak handles retaining template targets. Default
initialization now remaps them alongside hard references.

All 29 selected native targets passed on macOS arm64 Debug DurinEditor in
`Build/PackageStage3.xml`. The selection matches Stage 2. New tests inspect
typed tags for authoritative identity, fixed and required structs, negative
enum values, NaN payloads, signed zero, native fields and default children.
A saved asset reload verifies changed defaults, pinned intent, name spelling,
soft paths and weak subobject pairing. Existing package tests cover nested
containers, type-default evolution, omitted imports, missing defaults and
rollback. Editor, transaction, duplication, snapshot, cook and Sandbox
consumers passed. Historical fixture comparison, performance measurements
and the Core ABI gate remain open for Stage 4.

### Stage 4 evidence

The Stage 4 changes on `619ffb67d` remove the last nine test calls and the
standalone planner, including its value trees, recursive diff and diagnostics.
Both workspace projects are free of planner and logical save-hook references.
Core still decodes structured reads for `FPackageLoadArchive`. The field key
continues to order override tokens and check harvested field descriptors.
Capture reports graph and identity diagnostics directly. Missing struct
defaults use a capture reason and schema name. Graph mismatch maps to
`PackageCapture/InvalidObjectGraph`.

`LargeBlobRoundTripsThroughDeltaAndPropertySnapshot` reads the emitted
length-prefixed Blob above the field-count limit and restores a snapshot.
The paired-export test checks a changed native struct and default Blob omission.
Package tests check count and Map key drift with an existing linker in both
save modes. The override test uses an existing native field to check rejection.

On macOS arm64 Debug DurinEditor, `build all` passed after the Core ABI
change. All 30 native targets passed with no skipped targets in
`Build/PackageStage4.xml`. The selection adds `CoreUtilityTests` to the
29 Stage 3 targets for byte archive coverage. The checked-in pre-switch
DAST v18 samples served as historical inputs. `MaterialEditingPersistenceTests`
loads `NestedSurface` (two functions and a material), edits, saves and reloads
through a material instance, checking bindings and scalar values. `TextureTests`
covers cooked Texture2D, TextureCube and VolumeTexture fixtures. Authored Delta,
Complete and cook tests exercise tag baselines, provenance, references, drift
and rollback. No format change was required.

### Stage 4 capture measurements

The first three columns of measurements and the live peak compare `9204bd463`
(the original planner), `c8d08610e` (Stage 4) and the harvest changes on
`c8d08610e` in that order. Temporary peaks compare the original and final
implementations. All sizes are MiB. Time is in milliseconds per capture.

| Workload and mode | Time | Allocations | Cumulative bytes in MiB | Live peak | Temporary peak |
| --- | ---: | ---: | ---: | ---: | ---: |
| array Delta |220.77 → 43.29 → 38.45 |328280 → 154 → 149 |199.328 → 30.012 → 15.013 |52.017 → 22.506 → 15.008 |52.017 → 0.009 |
| array Complete |221.38 → 43.06 → 38.0 |328150 → 190 → 179 |199.312 → 30.023 → 15.024 |52.017 → 22.506 → 15.016 |52.017 → 0.009 |
| map Delta |163.6 → 66.31 → 47.25 |259029 → 90645 → 49468 |61.099 → 16.966 → 9.408 |22.360 → 10.968 → 6.156 |22.360 → 1.654 |
| map Complete |162.9 → 64.68 → 45.95 |258865 → 90666 → 49485 |61.075 → 16.976 → 9.417 |22.359 → 10.974 → 6.162 |22.359 → 1.654 |
| instances Delta |137.27 → 25.88 → 25.06 |252443 → 47074 → 43790 |39.733 → 4.133 → 2.903 |6.159 → 2.066 → 0.921 |5.953 → 0.549 |
| instances Complete |101.21 → 39.53 → 31.6 |189338 → 69634 → 61223 |31.838 → 9.858 → 8.154 |10.124 → 5.192 → 4.078 |6.494 → 0.426 |
| bulk Delta |99.99 → 71.28 → 71.26 |541 → 136 → 150 |8.079 → 8.011 → 8.016 |8.036 → 8.006 → 8.012 |0.036 → 0.013 |
| bulk Complete |99.62 → 71.4 → 70.91 |407 → 178 → 185 |8.064 → 8.024 → 8.028 |8.027 → 8.015 → 8.020 |0.027 → 0.013 |

A temporary `CoreObjectTests` fixture measured `FSavePackageContext::Capture`
on macOS arm64 Debug DurinEditor. Each run used two warmups, seven uninstrumented
timings and three separate allocation samples. The table reports medians.
Each mode started with an empty linker per sample and reused the live fixture.
Fixtures varied one payload on the same class. They used 65,536 int32 values,
4,097 string keys with two-field struct values, a root with 512 instances of
the same class, or 8 MiB of native bulk. The bulk CDO declared a one-byte
payload so the old writer could match the native field. Encoding and file I/O
were outside the measured region.

The macOS malloc logger tracked requested heap bytes on the capture thread.
Live peak includes allocated output. A second run replayed allocation lifetimes
excluding blocks still live at return to measure temporary peak. Its allocation
totals and live peaks matched the first run. The old Delta serializer visited
the fixture CDO. Neither final mode visited it. Source inspection confirms the
writer reads paired defaults directly. Samples, probe scripts and
`results.csv` are under `Build/HarvestStudy/`. These local timings are sensitive
to host load. They do not establish a release throughput guarantee.

The largest remaining array allocation holds the detached linker elements.
Map token buffers now grow once per traversal instead of once per entry.
Sharing reflected declarations pays off most for repeated instances. On the
single-export bulk fixture the declaration index adds 14 Delta allocations
and seven Complete allocations over Stage 4 with little time change.

The same 30 native targets passed after removing the probes
(`Build/HarvestStudy/validation.xml`), including checks for a missing canonical
key token and independent native field types across exports. The ABI build
receipt remains applicable because these changes are private to CoreDObject.
Changed documentation and the plan archive audit passed with existing
historical link warnings.

## Goal

Make a reflected property's eligibility, baseline, override intent and identity
available before opening its output field. Harvest the selected package graph,
then write selected exports through the same serialization entry. Retain the
detached linker, existing tag and baseline encoding, version handling, cooked
filtering and transactional publication. Leave UE binary interoperability,
unversioned serialization, new override operations and unrelated GC work outside
this migration.

### Source comparison

The reference is the local Unreal Engine 5.8.4 release under
`Engine/Source/Runtime/CoreUObject/Private/UObject/`. Line numbers identify
the reviewed snapshot. Follow the symbols when the reference changes.

| UE source | Responsibility used here |
| --- | --- |
| `SavePackage2.cpp` lines 393, 2786 and `SavePackage/PackageHarvester.cpp` lines 642, 1028–1032 | `HarvestPackage` walks serializers to find exports, imports and dependencies. `WriteExports` serializes exports using the save archive. These roles permit additional passes when graph selection changes. |
| `Obj.cpp` lines 2031–2094 | `SerializeScriptProperties` chooses the comparison object and class before entering tagged traversal. Keep Durin's existing default graph mapping. |
| `Class.cpp` lines 1476, 1577, 1992–2073 | Versioned save checks archive policy, transaction state and property eligibility, resolves value and default addresses, then considers overriding or identity before emitting a tag. The load branch resolves incoming tags against properties. |
| `PropertyTag.cpp` lines 534–573 and `Class.cpp` lines 3350–3420 | Tag handling delegates value serialization to the property. Nested structs carry defaults into their own traversal. Keep Durin's typed field representation and whole fixed-array tags. |

UE supplies the division of responsibilities. Durin still needs explicit
struct baseline bytes, canonical Map tokens, detached linker indices and
authored provenance. Preserve the existing contracts in
[Serialization](../../../Runtime/ObjectSystem/Serialization.md),
[Property Overrides](../../../Runtime/ObjectSystem/PropertyOverrides.md) and
[Object Loading](../../../Runtime/Assets/Packages/ObjectLoading.md) until their
respective implementation changes land.

## Consumer audit

Search results distinguish invocations from declarations, definitions, header
includes and helpers implemented in the same translation unit. There is one
production call and 32 test calls to `BuildDefaultDeltaPlan`. All are in
Engine. Sandbox has no direct planner references.

### Production paths and migration owners

| Current edge | Required behavior and disposition |
| --- | --- |
| `PackagePersistence.cpp` → `FSavePackageContext::Capture` in `PackagePersistence.h` → `CapturePackageLinker` | Sync and async saves share live capture before detached writing. Use one public `EPackageSaveMode` with Delta and Complete. Put it at the common capture boundary, remove the translation to `EDefaultDeltaMode` and derive the effective policy once. |
| Engine `AssetPackageOperations.cpp`, `AssetPackageLinkerCapture.cpp`, `CookedPreparation.cpp` | File saves, in-memory encoding and cooking forward capture settings through the context. Preserve filters, redirects, external roots, target, bulk and editor-only selection. Nonempty save overrides and cooking select complete output. `AssetPackageOperations.cpp` and `AssetPackageLinker.h` directly include the planner header without using its types. Remove both includes and supply actual dependencies. |
| `PackageCapture.cpp` lines 1179–1335 | The sole builder call follows graph freeze, package Discovery, optional cooked pruning and recapture, payload capture and manifest verification. Move default pairing to the selected graph. Keep graph mutation checks, Outer order, export snapshots and failure atomicity. |
| `BuildLinkerTables` and `FPropertyMaterializer` in `PackageCapture.cpp` | Today they join by source index, field key and structured element slot to derive `bUseClassDefaults`, omission, provenance and struct baseline. Record these decisions directly on emitted records. Keep canonical export remapping, type adaptation, reference fixups and bulk placement. Delete the parallel join and plan cardinality checks. |
| `PackageCapture.h`, error formatting and `ToError` | Replace the public planner cause with typed graph, archive, identity and override failures including path and limits. Delete join-only `DeltaGraph`, `DeltaObject` and `MissingDeltaField` errors when the join disappears. Preserve caller-visible failure and unchanged output. |
| `DefaultDeltaPlan.cpp` → `ValidateAuthoredOverridePath/Entries` in `AuthoredOverridePath.h` | Strict validation shares `CaptureChecked` independently of package save. `OverridableManager.cpp` uses it for edits, queries and bulk restoration. Move validation to the override owner before deleting capture. Cover duplication, editor actor copy and Engine load fallback as well as saves. |
| `Archive.cpp`, `OverridableManager.cpp`, `DefaultDeltaFields.h` | Observed restoration and metadata eligibility borrow planner limits. Move bounds to the owning traversal and override contracts. Keep case-sensitive declaring type/name ordering including numeric suffixes for path comparison. Drop plan-specific key projection and lookup. Move descriptor equivalence to archive schema code where still needed. |
| Core `Serialization/Archive.cpp` and `Archive.h` | The planner is the only override of `TryCaptureLogicalPrimitive/Text`. Retire the save hooks and primitive call-site branches after migration. Keep the kind enums and `TryLoadLogicalPrimitive/Text` used by `AssetPackageLoadArchive.cpp`. Keep reflected value notifications used by transactions and AssetTools. |
| `PackageFormat.cpp`, `PackageReader.cpp`, `AssetPackageLinkerLoader.cpp`, `AssetPackageLoadArchive.cpp` | Downstream contracts are encoded tags, default initialization, reference remapping and restore evidence. Keep read compatibility with existing packages, legacy field resolution, missing-field handling, PostDeserialize and load rollback. No planner object crosses this boundary. |
| `AssetObjectLoadTiming.h` and `FAuthoredOverrideValidationWork` | Strict capture counts feed real load telemetry. Remove the full-capture metric and its producer together when full capture disappears. Retain useful fast/fallback reasons and path visits. Update the logging contract in the same change. |

At the audit revision each live export in an unpruned save entered package capture
twice and logical capture twice, even in Complete mode. Delta also serializes
paired defaults twice and may capture struct defaults. The lightweight
`FDiscoveryManifest` reduced logical allocation but package Discovery still
builds `FCapturedNode` children and calls `EqualNode`. Remove both duplicated
representations. A fixed number of serializer calls is not an API guarantee.

## Selected architecture

1. **Package selection** stays in CoreDObject. Freeze the filtered graph and
   prepare class defaults only for relative exports. Reuse `FDefaultObjectGraphMap`
   with scoped dynamic roots and resume the owner's pairing on return. Missing
   constructor-created children fail before publication. Engine supplies policy
   and consumes the linker. Core remains independent of reflection.
2. **Property traversal** starts at `DObject::Serialize` →
   `SerializeDObjectProperties` → `SerializeReflectedFields` in `Archive.cpp`.
   Extend this common traversal in place. Keep default pointers, graph and
   inherited replacement state scoped to the current object/value. Resolve
   eligibility, filters and save substitutions before comparison and opening
   a field. Keep archive-purpose checks for transactions, duplication, snapshots
   and load. Avoid a second property loop or a new virtual interface per kind.
3. **Identity and value I/O** belong to the property layer. Reuse
   `ComparePropertyValuesWithDefaultGraph` and the typed result from
   `Property.cpp`. Unsupported identity fails explicitly. Reconcile persisted
   name spelling versus `FName` equality, soft paths, editor/transient selection,
   weak references, signed zero, NaN bits, signed enums and authoritative struct
   identity before switching. Preserve editor comparisons. `SerializePropertyValue`
   owns item encoding and nested traversal. Avoid recursively comparing the
   same changed subtree at every depth. For ordinary composite fields defer
   committing the enclosing tag until child emission is known where useful.
4. **Override intent** belongs to `FOverridableManager`. Read one immutable
   snapshot per object and use the active field path. Calling the public
   validating route query per property would re-enter serialization. Preserve
   exact replacement, structural ancestors, normalization to container boundaries
   and inherited replacement. A stale missing field, index or canonical key can
   be skipped on save without editing the ledger. Strict edits and restoration
   reject invalid routes atomically. Distinguish an unavailable key from a
   missing one. Keep the restricted observed-load proof and its one-use lifetime.
5. **Native serializers** continue emitting complete named values without a
   reflected default-copy contract. Preserve reflected Forced boundaries. An
   optional native field need not exist on the CDO. Its presence and schema
   must be stable across harvest and write for the same selected live object.
   Reject native-only edit paths and skip their historical Forced intent
   when loading complete values. Unsupported reflected custom
   structs still fail where a reliable persistent contract is absent.
6. **Harvest and writing** share selection and override semantics. Harvest
   captures graph edges, imports, dependencies, versions, bulk descriptors and
   bounded schema evidence. The writer checks this evidence as it emits tags.
   Preserve dependencies currently collected before omission, including
   default-equal references. Test their import and dependency tables explicitly.
   Separate reference discovery from payload omission where necessary. Rebuild
   harvest data after cooked pruning. Validate native descriptor, count, Map
   key and graph drift without a second payload tree. Match by field identity
   where order is immaterial and retain order for positional values and reference
   streams. Canonicalize output once at the linker boundary.

### Emission rules to preserve

| Input | Observable result |
| --- | --- |
| Relative export and corresponding initialized parent | Use class defaults, omit identical eligible fields, patch changed nested structs with Parent. Reference comparison honors corresponding subobjects. |
| Eligible struct elements in fixed arrays, arrays and Map values | Use TypeDefault where independent deltas are allowed. Missing eligible defaults fail. Keys and atomic elements are complete. A type-relative hard-reference subtree stays complete. |
| Required or overridden descendants | Keep enclosing tags even when parent identity succeeds. `AlwaysSerialize` emits complete data with ordinary provenance unless independently forced. Forced boundaries pin complete descendants. Structural ancestors remain Explicit. |
| Complete, cooking and per-save substitutions | Skip default pairing and type-default reads. Respect existing selection and replacement policy. Complete authored output preserves real Forced intent without creating new ledger entries. Cooking does not consume authored intent. |
| Blob and authored bulk | One atomic field each. Compare exact bytes or verified logical content as applicable. Keep field, byte, alignment and allocation limits independent. |

## Test contract migration

The following table covers every direct builder test in
`Engine/Tests/Native/CoreDObjectTests/Private/ReflectionTypeTests.cpp`
and `Engine/Tests/Native/AssetTests/Private/PackageTests.cpp`. Counts describe
source sites at the audited revision. Replace assertions in the same change
that establishes equivalent coverage. Do not expose a diagnostic plan, trace
archive or compatibility wrapper for these tests.

| Test | Calls | Replacement evidence |
| --- | ---: | --- |
| `StructTypeDefaultPlanningKeepsRequiredAndCompleteSubtrees` | 4 | Inspect struct baseline bytes, required tags and complete subtrees in Delta, Complete and cook. |
| `CompletePlanUsesOnlySelectedObjects` | 2 | Verify filtered exports and excluded descendants via package capture. Retire arbitrary input-span ordering and null-plan tests. Validate invalid package input at its real entry. |
| `StructTypeDefaultUnavailableFailsOnlyRelativePlanning` | 2 | Fail relative save with a typed missing-default error, preserve output and succeed in Complete. |
| `DeltaPlanResumesOwnerDefaultsAfterDynamicSubtree` | 1 | Check sibling and dynamic-child pairing through graph tests and a round trip with distinct defaults. Remove positional CDO pointer assertions. |
| `DefaultDeltaPlanCanonicalizesReflectedAndNativeClassDifferences` | 9 | Split identity, snapshot and persistence checks. Cover changed Blob, enum sign, fixed arrays, nested values, float bits, stable native tags, reordered fields, malformed counts, Map token drift, late fields and depth/path bounds. Verify live values and prior output survive failure. |
| `DefaultDeltaPlanUsesAuthoritativeStructIdentity` | 2 | Check custom identity at the property boundary and actual emitted or absent fields. |
| `OverriddenPropertySetIsCanonicalTransactionalAndCopied` | 5 | Keep ledger, inheritance, native route rejection, copy and PIE failure tests. Assert ancestor and replacement provenance on tags. Compare deterministic output instead of plan equality. |
| `AuthoredOverridesReplaceContainersAcrossStructuralEdits` | 3 | Keep key reorder, removal, unavailable token and whole-container normalization. Inspect complete forced values after edits. |
| `NoDeltaEmitsCompleteGraphWithoutManufacturingOverrides` | 2 | Verify complete exports and unchanged ledger, including native drift rejection. Delete recursive inspection of baseline-free plan nodes. |
| `TypeDefaultContainersEvolveAndForcedSnapshotsRemainComplete` in AssetTests | 2 | Remove the preliminary repeated-plan comparison. Keep sparse, complete and forced encoding, change registered defaults and reload. Check deterministic tags or bytes with fixed metadata. |

Also migrate the five direct NoDelta capture calls in
`ComponentMutationTests.cpp` (`StructuralEditsRestorePackageContentsAndDirtyState`)
to `FSavePackageContext` in Complete mode. Preserve undo, redo and dirty-state
checks. Move fixture limits to the responsible archive or override tests.

Use existing independent tests as anchors. `PackagePersistenceTests` covers
Engine-free capture, filters, bulk, frozen graph failures and publication.
`AssetPackageTests` covers dynamic ownership, legacy fields, sparse replacements,
observed versus strict restoration, per-save substitutions and rollback.
Keep the existing material graph and cook round trips. Add cases for equal
external references, native fields differing from the CDO, required descendants
under identical parents and failed writes leaving prior output untouched.
Use package-level fixtures for persistent behavior and small property tests for
identity. Never retain a production API solely to inspect intermediate nodes.

## Implementation Stages

### Stage 0: Audit planner consumers and select ownership

- [x] Inspect UE tagged save/load, harvest and export writing and trace the paired Durin entry points.
- [x] Inventory direct builder calls, independent validation, includes, shared bounds, archive hooks, loader behavior and telemetry.
- [x] Classify all 32 test call sites and select replacement evidence, retained wire semantics and deletion boundaries.

### Stage 1: Establish observable coverage and separate override validation

Depends on Stage 0. Strict override validation must work without a logical tree.

- [x] Add the missing output and failure cases above using existing package fixtures. Remove redundant repeated-plan assertions already covered by package behavior.
- [x] Move path validation out of `DefaultDeltaPlan.cpp`. Use reflected metadata and live selectors for every route. Verify native-only rejection and historical complete values, canonical token diagnostics and atomic batch publication.
- [x] Move shared field keys and validation limits to their owners. Remove stale Engine includes. Reconcile load timing fields and the override and loading documents.
- [x] Verify override edits, copy/PIE, strict and observed restoration and stale routes without `CaptureChecked` on the validation path. No unchecked restore API.

### Stage 2: Separate package harvest from complete export writing

Depends on Stage 1. Complete saves and cooks must run independently of the planner.

- [x] Consolidate save mode at the capture boundary and migrate component mutation tests. Keep a private Delta-only caller until Stage 4.
- [x] Replace payload-shaped package Discovery and `EqualNode` with bounded harvest evidence checked during writing. Retain graph and dependency validation after pruning. Keep serializer drift diagnostics at this package boundary.
- [x] Emit Complete baselines and real authored provenance directly. Transfer malformed shape, unsupported type and depth, count and path checks before removing NoDelta planning. Migrate every NoDelta and cooking builder test now. Keep shared coverage for relative output until Stage 4.
- [x] Verify cooked pruning, per-save filters, substitutions, native drift, deterministic references, versions, bulk metadata, empty and previously populated outputs on failure, and Complete load without CDO initialization.

### Stage 3: Move relative decisions into reflected traversal

Depends on Stage 2. Establish a property-level implementation that can replace the remaining save path.

- [x] Prepare scoped object/default pairing on the selected graph. Exercise dynamic roots, missing children and reference remapping.
- [x] Establish identity parity for the cases above, including editor consumers. Carry parent and type defaults into nested traversal and resolve forced or required descendants before omission.
- [x] Emit baseline and provenance at field/value creation. Keep native data complete. Test changed and equal values, nested containers, authoritative identity, unavailable defaults and unchanged transaction, snapshot and duplication behavior.
- [x] Demonstrate with linker records and reload that omitted values follow changed defaults and pinned values remain stable. Avoid a shipping dual-write switch or an additional persistent decision tree.

### Stage 4: Switch Delta saves and delete the standalone planner

Depends on Stage 3. Every production save must use harvest and tagged export writing.

- [x] Route normal saves through the new property path. Remove plan joins from materialization and retain only conversion needed by the detached linker. Preserve existing DAST v18 reads, canonical order, imports and publication semantics.
- [x] Migrate all remaining test rows. Delete `BuildDefaultDeltaPlan`, the plan types and header, logical tree, `CaptureWithDiscovery`, `CaptureChecked`, default capture, recursive comparison and planning, plan-only error variants and unused field lookup code. Update explicit build source lists where applicable.
- [x] Remove unused Core save hooks after checking both projects. Retain the independently consumed load and reflected notification paths. Search both projects for planner symbols, includes and obsolete counters. Resolve every surviving dependency at its owner.
- [x] Replace the runtime planning section with the implemented property and package contracts. Reconcile [override restoration](../../../Runtime/ObjectSystem/PropertyOverrides.md) and [load timing](../../../Runtime/Assets/Packages/ObjectLoading.md). Record evidence below before closing.

## Acceptance and evidence

Follow [build selection](../../../Agents/BuildAndRun.md) and
[test selection and result reuse](../../../Agents/Testing.md#choose-execution).
Run affected targets together per preset. Use `CoreObjectTests`,
`PackagePersistenceTests` and `AssetPackageTests` for the common boundary.
Include `CoreObjectReplacementTests`, `CorePropertyValueSnapshotTests` and
`CoreTransactionContractTests` for shared traversal and override changes,
`LevelMutationTests` for the direct capture migration, and `AssetCookTests`,
`CookFunctionalTests` for filtered content. Use `MaterialEditingPersistenceTests`
for large graph round trips and `MaterialEditorInteractionTests` for the
existing editor use of graph-aware property comparison.
Check target ownership again when each stage lands. Exercise Engine and Sandbox
consumers of changed public headers. Removing virtual methods from Core
`FArchive` changes a foundational ABI across modules. Require an all build at
that point and assess native test breadth independently under the test workflow.

- [x] Record tested revisions, targets, modes, fixture inputs, results and remaining gates in Current Status. Capture representative v18 fixtures before switching writers. Read these fixtures and verify new exports against expected tags, references, provenance, baselines and loaded values. Check rollback on malformed data and drift.
- [x] Compare allocations, peak temporary memory and capture time before and after on the same large scalar array, nested Map of structs, repeated class instances and native bulk fixtures in Delta and Complete. Keep raw samples under `Build/` or CI. Confirm by code inspection and profiling that live data and CDOs are no longer serialized into independent planner trees. Avoid timing thresholds and exact traversal counts in correctness tests.
- [x] Validate updated documentation and the plan lifecycle. Close only after the implementation, consumer migrations and final relevant evidence are complete.

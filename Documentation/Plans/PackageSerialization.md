# Package Serialization Plan

Summary: Separate DAST decoding and validation from value ownership while preserving asset compatibility.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stages 0 through 4.6 are complete. Keep v19 and the measured tag-driven
path. Stage 4.7 will evaluate field lengths against the remaining cost of
locating nested record boundaries. Worker preparation, alias collision checks
and native name lookup still need separate consideration.

Stage 4.4 passed `AssetPackageTests`, `CoreObjectTests` and
`EditorAssetWorkflowTests` on Windows MSVC x64, `Win64-Debug-DurinEditor`.
That stage changed only contracts and tests against `4e9af99cf2`.

Stage 4.1b changed contracts and tests only. `CorePropertyValueSnapshotTests`
and `EditorPropertyTests` passed on Windows MSVC x64, `Win64-Debug-DurinEditor`.
The decoder may leave partial writes. Single-target editor publication restores
directly into live storage, so review that caller before changing load storage.

Stage 4.1 kept production code at `5ae7b3ce95`. With the revised tests,
`PackageWriterContractTests` and `AssetPackageTests` passed on Windows
MSVC x64, `Win64-Debug-DurinEditor`. Coverage included out-of-order export
restoration, retained data estimates, type errors, dependency filtering,
PostLoad suppression and retry. Stage 4.1 allowed later field matching
within the failure boundaries.

Stage 3 (`b6ad2a095c`) separated byte validation from tree construction.
Stage 4 originally expanded fields for schema review and replayed unchanged
exports during restoration. Stage 4.2 removes that extra expansion.

### Stage 4.6 evidence

UE 5.8 `CoreUObject/Private/UObject/Class.cpp` reads tags, resolves properties,
dispatches their values and uses `Tag.Size` to skip payloads. Its binary
formatter ignores `EnterField` names. Durin retains named native reads and
v19 has no per-field length. The reader now stores compact name ids, interned
types and value offsets. Each nonempty record identifies its parent and
Map-key context. This removes per-field end offsets and container position
lists. The owner still walks compact tags to prepare worker-safe bindings,
handle removed ancestors and detect sibling collisions. It resolves a stored
field schema once per package and target class. Repeated occurrences borrow
that binding. Complete reflected records and objects visit bound tags through
the ordinary property transfer. Native and explicit field requests can still
look up names. Omitted-member callbacks, positional intrinsics and inherited
records retain declaration traversal.

Windows MSVC x64, `Win64-Debug-DurinEditor`. Separate runs drifted even on
the texture control. A temporary binary alternated Stage 4.5 (`e638d6d58a`)
and the new path, sharing a reader wrapper and switching the index, binding
and archive implementations. Two runs each used four warmup pairs and 40
measured pairs per asset, reversing order per pair. Files were warm and the
requested package was unloaded before each synchronous `LoadPackage`.
Times are medians. Changes are median paired ratios across 80 pairs per
asset. CPU measures owner thread cycles. Retained capacity comes from
separate reader processes at handoff, before the binding cache is built.

| Sandbox asset | Before ms | After ms | Paired time | Paired CPU | Retained bytes before | After |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| GPUInstanceCulling64 | 45.87 | 36.14 | -21.3% | -25.2% | 38,725 | 33,629 |
| GrayboxStage15 | 66.13 | 57.44 | -13.3% | -14.7% | 36,672 | 33,236 |
| VT_Cloud_Detail_Voronoi_64 | 5.77 | 5.61 | -2.6% | -4.5% | 179,286 | 179,078 |

The two levels improved in 76 and 75 pairs. Treat the small texture change
cautiously. The 128-export string fixture fell from 976,051 to 970,931 bytes.
Reader process peak working set changed from 25,874,432 to 25,829,376 bytes.
This small delta does not establish a lower peak during object restoration.

Two exploratory runs used 40 triples each. Re-reading complete tag headers
reduced level handoff to 26,533 and 30,368 bytes but increased paired time
by 23.6% and 10.2%. Retaining only the type alongside byte ranges still
cost 17.5% and 7.5%. Switching dispatch alone on the original index changed
time by +0.2% and -2.3%. Reusing the verified name ids and sharing bindings
account for most of the benefit. Local samples are in
`Build/stage4cpu/{paired46,ids46,cost46a,cost46}.csv`,
`Build/before46.txt` and the last four rows of `Build/final46.txt`.

After removing all probes, the nine Stage 4.5 test targets passed alongside
`PackagePersistenceTests`, `PackageRegistryContractTests`, `AssetBulkContainerTests`,
`AssetRuntimeLifecycleTests`, `WorldTests` and `EditorAssetWorkflowTests`.
The source-release test checks native ownership and provenance on both exports.

### Stage 4.5 evidence

A temporary Windows MSVC x64 `Win64-Debug-DurinEditor` probe alternated
the Stage 4.4 archive and the same archive with key reconstruction and
token notification disabled. Both shared the reader and schema walk. Each
in-memory v19 export held 512 entries with string values. Four warmup pairs
preceded 40 timed pairs per key type, reversing order on each pair.
Times are medians in ms. Percentages are medians of paired changes.

| Key | Restore before | After | Change | Read + bind + restore before | After | Change |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| int32 | 34.37 | 27.60 | -19.6% | 46.85 | 40.19 | -13.9% |
| Struct with one float | 92.77 | 51.45 | -44.3% | 133.38 | 91.83 | -30.8% |

The probe timed `FPackageLoadImage::Read`, field preparation and
`SerializeExport` on a reused test object. It excluded disk I/O, graph
construction, override publication and PostLoad. These isolate the redundant
work before final cleanup. They do not predict end-to-end asset load time.
Local samples are in `Build/key45.csv`.

After removing the special key binding states, a temporary probe checked
both key types in authored and cooked archive contexts and read an authored
Struct key with a renamed member and a removed nested record. The retained
test checks that Forced members under two Map values restore both entries
and publish one container replacement.

After probe removal, `AssetPackageTests`, `PackageWriterContractTests`,
`PackageLinkerContractTests`, `CoreObjectTests`, `CorePropertyValueSnapshotTests`,
`CoreTransactionContractTests`, `EditorPropertyTests`, `AssetPackageReloadTests`
and `CookedMeshLoadingTests` passed on the same preset.

### Stage 4.3 evidence

Windows MSVC x64, `Win64-Debug-DurinEditor`. The same paired protocol as
Stage 4.2 compared its tree restoration (`e02b1f541a`) with direct reads.
Both paths shared the reader wrapper. The control disabled indexing and
used the old property storage. Two runs each alternated four warmup pairs
and 40 measured pairs per asset, reversing order per pair. Files were warm
and the package unloaded before each synchronous `LoadPackage`. Times are
medians. Paired changes use median ratios over 80 pairs per asset. CPU
measures owner thread cycles. These samples precede final cleanup of the
test-only archive input and removal of the probes.

| Sandbox asset | Before ms | After ms | Paired time | Paired CPU | Retained bytes before | After |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| GPUInstanceCulling64 | 87.16 | 81.77 | -5.1% | -8.6% | 15,013 | 38,725 |
| GrayboxStage15 | 124.01 | 112.65 | -8.9% | -8.6% | 25,128 | 36,672 |
| VT_Cloud_Detail_Voronoi_64 | 9.32 | 9.57 | +3.2% | +11.1% | 189,681 | 179,286 |

Separate reader runs measured retained capacity at handoff. The flat field
index costs more on levels and is released in stages during binding and
restoration. The 128-export string fixture grew from 961,715 to 976,051
bytes. Reader process peak working set across the four inputs changed from
25,788,416 to 25,878,528 bytes. This small difference cannot establish an
end-to-end peak memory improvement. Single-export restoration now rereads
leaf data previously kept from validation. Keep one path and revisit this
cost with release measurements before considering a cache.
Local samples are in `Build/stage4cpu/paired43a.csv`,
`Build/stage4cpu/paired43.csv` and the first and last four rows of
`Build/stage43.txt`.

The ten Stage 4.2 targets plus `CorePropertyValueSnapshotTests`,
`CoreTransactionContractTests` and `EditorPropertyTests` passed after probe
removal. Authored and cooked package loads can populate new objects directly.
Existing objects in partial packages keep their values. Snapshot, editing
and property copy retain their own failure handling.

### Stage 4.2 evidence

Windows MSVC x64, `Win64-Debug-DurinEditor`. Separate process timings drifted
even on the control. A temporary probe alternated the Stage 4.1b schema walk
and the new path in one binary, reversing order on each pair. The baseline
used the same payload wrapper, skipped route retention and replayed unchanged
multi-export fields. Each of two runs used four warmup pairs and 40 measured
pairs per asset. Files were warm and the requested package was unloaded before
each synchronous `LoadPackage`. Times are medians. Changes are medians of
per-pair ratios across both runs. CPU measures owner thread cycles.

| Sandbox asset | Before ms | After ms | Paired time | Paired CPU | Retained bytes before | After |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| GPUInstanceCulling64 | 100.21 | 78.02 | -22.8% | -26.5% | 14,629 | 15,013 |
| GrayboxStage15 | 128.07 | 118.52 | -7.4% | -8.7% | 23,288 | 25,128 |
| VT_Cloud_Detail_Voronoi_64 | 8.91 | 8.28 | -0.9% | +0.2% | 189,601 | 189,681 |

Separate reader runs at `34ae8976c6` and Stage 4.2 measured retained capacity
at handoff, including import routes before admission releases them. The 128-export
string fixture grew from 957,619 to 961,715 bytes. Reader process peak working
set across all four inputs was 25,739,264 and 25,735,168 bytes. Treat that
difference and the texture timing as noise. The measured level gains support
releasing routes after admission and avoiding a package-wide field cache.
Local samples are in `Build/stage4cpu/paired42a.csv`, `Build/stage4cpu/paired42.csv`
and the last eight rows of `Build/stage42.txt`.

After removing the probes, the eight Stage 4 targets listed below passed
along with `CookedMeshLoadingTests` and `WorldTests`. The directory test covers
authored and cooked import handoff while excluding local references.

### Stage 4 evidence

Windows MSVC x64, `Win64-Debug-DurinEditor`, baseline `b6ad2a095c` and
that revision plus Stage 4. A temporary reader test compared retained byte
estimates from `ReadPackageMetadata` and `FPackageLoadImage::Read` with
external bulk left resource-backed. Each run used a fresh process, the same
inputs in the order below and the same mounts. The new reader also expanded
and released fields for schema review and took each export for restoration.

| Input | Exports | Main bytes | Before | After |
| --- | ---: | ---: | ---: | ---: |
| Sandbox GPUInstanceCulling64 | 10 | 9,123 | 360,681 | 14,629 |
| Sandbox GrayboxStage15 | 31 | 8,713 | 174,106 | 23,288 |
| Sandbox VT_Cloud_Detail_Voronoi_64 | 1 | 176,000 | 189,601 | 189,601 |
| Writer fixture with 512 strings of six bytes per export | 128 | 926,120 | 27,282,867 | 957,619 |

The process peak working set measured by `K32GetProcessMemoryInfo` reached
78,327,808 and 26,968,064 bytes respectively. The synthetic input was generated
before both runs and dominated the peak. Local samples are in `Build/stage4.txt`.
These observations cover the reader only. Replaying unchanged exports costs
additional decoding on the owner thread. The subsequent load probe below measures this cost.

All eight targets passed with final code and tests on the same preset.
`PackageWriterContractTests` covered canonical v19 round trips, rehashed
mutations, source release, out-of-order bulk offsets and edited fields.
`PackagePersistenceTests`, `PackageLinkerContractTests`,
`PackageRegistryContractTests`, `AssetPackageTests`, `AssetBulkContainerTests`,
`AssetRuntimeLifecycleTests` and `AssetPackageReloadTests` covered consumers.

### Load probe and UE 5.8 comparison

A temporary Windows Debug probe timed synchronous `LoadPackage` with warm
files and the requested package unloaded. Separate runs of `b6ad2a095c` and
`5ae7b3ce95` showed control drift. In the Stage 4 binary, two runs rotated
eager decode, Stage 4 and reuse of schema values. Each run used four warmups
and 40 samples per asset and strategy. Median paired slowdowns versus eager
decode were 55% on GPUInstanceCulling64 and 45% on GrayboxStage15. The
single-export texture control showed little change. Reusing fields recovered
part of the loss but retains a package tree. Local samples are under
`Build/stage4cpu/`. These diagnostics establish no timing threshold.

## Goal

Keep v19 encoding and validation in CoreDObject. Engine owns asset policy and
object restoration. Keep detached values available for editing and rewriting.
Use the [test workflow](../Agents/Testing.md) for affected readers and consumers.
Each stage builds on the preceding stage.

## Implementation Stages

### Stage 0: Narrow serialization contracts

- [x] Focus contracts and tests on observable behavior (`9a1f551682`).

### Stage 1: Unify persisted type identity

- [x] Share property type identity and fix the three round trips (`51c647e403`).

### Stage 2: Move value transfers to properties

- [x] Route reflected transfers through property implementations (`b2f0a4e8f8`).

### Stage 3: Separate package validation from value tree construction

- [x] Use one decoder for full reads and asset byte validation. Allow validation
  to discard values while retaining temporary keys for canonical map checks.
- [x] Verify v19 round trips, malformed inputs, bulk handling and asset consumers.

### Stage 4: Reduce runtime load storage

- [x] Measure retained bytes and peak memory on representative packages. Use
  export ranges to reduce retained values where the measurements justify it.
- [x] Remove the temporary `FValueTreeBuilder` and keep a single v19 decoder.
- [x] Verify source lifetime, validation before construction, async failure
  isolation and equivalent restored objects.

### Stage 4.1: Narrow package load contracts and tests

- [x] Compare UE 5.8 tagged loading and failure handling with Durin. Preserve
  [dependency and failure boundaries](../Runtime/Assets/Packages/ObjectLoading.md)
  without requiring a separate field walk or a specific materialization order.
- [x] Exercise failure isolation, source lifetime, binding and storage estimates
  without changing production code. Validate the affected tests and contracts.

UE 5.8 `CoreUObject/Private/UObject/Class.cpp` resolves tags during loading
and dispatches conversion or `SerializeItem`. In
`Private/Serialization/AsyncLoading2.cpp`, one export error path advances the
archive and clears the error without undoing writes. Durin keeps its first
failure and discards failed candidates. Construct-free inspection remains
a separate consumer requirement.

### Stage 4.1b: Narrow reflected value failure guarantees

- [x] Remove old-value assertions for failed Struct, Array, Map and snapshot
  reads. Keep repair ordering, malformed input rejection and failure causes.
- [x] Define [snapshot and copy recovery](../Runtime/ObjectSystem/Serialization.md)
  and [editor publication](../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md)
  separately. Keep production behavior and DAST v19 unchanged.

### Stage 4.2: Separate dependency admission from field restoration

- [x] Use validated dependency routes to select active imports without
  expanding every export for schema review. Preserve redirects, removed
  ancestors, native uses, shared targets, cooked closure checks and audit evidence.
- [x] Check ordinary and private loads, failure cleanup and retry. Repeat
  the load and memory comparison before selecting any caching strategy.

### Stage 4.3: Restore fields directly from validated data

- [x] Audit live restore targets before removing temporary storage. Keep
  required isolation at the operation that publishes or restores the value.
- [x] Let the load Archive resolve and consume fields during restoration.
  Retire redundant value construction where direct reads preserve v19 semantics.
- [x] Verify container and override behavior, callback ordering, source
  lifetime and malformed input rejection. Compare owner CPU, end-to-end
  latency and retained bytes against the Stage 4 samples.

### Stage 4.4: Narrow override, field order and audit contracts

- [x] Check [whole-container restoration](../Runtime/ObjectSystem/PropertyOverrides.md)
  from historical Forced descendants and preserve explicit path validation.
- [x] Remove arbitrary named-field lookup requirements. Keep missing-field
  defaults, cooked consumption failures and scoped migration callbacks.
- [x] Check compatibility decisions and reported identity changes without
  requiring a separate path per repeated element. Keep production unchanged.

### Stage 4.5: Remove redundant Map key reconstruction

- [x] Restore package replacement intent at the owning container. Remove
  detached key reconstruction and its special binding state wherever possible.
  Keep explicit durable selectors and live queries strict.
- [x] Verify legacy nested Forced tags, key redirects, removed members and
  cooked loads. Preserve v19 canonical ordering, collision checks and wire
  validation. Compare load costs on scalar and structured keys.

### Stage 4.6: Prototype tag-driven reflected loading

- [x] Compare sequential reflected dispatch with the Stage 4.5 baseline on v19.
  Review native serializers separately and isolate any remaining lookup needs.
  Verify redirects, filtered fields, audit output, worker ownership and callbacks.
- [x] Repeat paired load and retained-memory measurements. Identify costs
  specific to finding payload boundaries after removing unnecessary indexing.

### Stage 4.7: Decide whether to add field lengths

- [ ] Compare the v19 prototype with a temporary length-delimited variant.
  Measure encoded size, validation work, load time and handoff memory on the
  same inputs. Include malformed lengths and removed subtrees.
- [ ] Record the decision and compatibility cost before save-side changes.
  Shipping a new format or migrating assets requires separate approval.

### Stage 5: Simplify save preparation

- [ ] Review duplicate map key work and reference remapping across capture and
  writing. Preserve deterministic output and validation of edited tables.

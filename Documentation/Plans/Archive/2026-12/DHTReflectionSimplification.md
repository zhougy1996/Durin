# DHT Reflection Simplification Plan

Summary: Consolidate DHT property extraction and type resolution, remove unused cache payloads, and limit export work to public symbols and required validation.

Last reviewed: 2026-12-18

Status: Archived
Completed: 2026-12-18

## Current Status

All stages passed on 2026-12-18. No acceptance gates remain open.

Stage 11 compared this commit's changes against `633a6812e`. All 109
CoreDObject and Engine headers matched for generated C++ and dependency
digests. Blocking imports of the new snapshot helper also produced identical
C++ for all 109 headers. The five default lexical benchmark headers matched
over three rounds each. Reports are under `Build/DHTStage11/`. The DHT
suite passed 603 cases with two Windows symlink skips. Both modules built
successfully with Win64-Debug-DurinEditor.

Stage 10 supersedes Stage 5's export of parameter defaults. Only the
declaring module needs them to generate runtime default tables. Against
`f40ade9ec`, the new two-module regression failed before the change and
passed afterward. A default edit updated the owner's generated table and
preserved export bytes, timestamp and consumer cache. A parameter type
change reparsed both modules.

The DHT suite passed 603 cases with two Windows symlink skips.
`CoreObjectTests` and `PythonReflectionIntegrationTests` passed on
Win64-Debug-DurinEditor, rebuilding CoreDObject and Engine. All 109 generated
header and source pairs matched Stage 9. The 295 exported symbols and
diagnostic dependencies matched after excluding the retired fields and
schema version. Reports are under `Build/DHTStage10/`.

Stage 9 tested `aec0c0094` plus this commit's changes. Source spelling now
stays in the parser for diagnostics. The target compiler determines field
layout. The full DHT suite passed 601 cases with two Windows symlink skips.
The fixture resolves dependencies strictly, and a regression test blocks
Clang size queries for scalar and fixed-array properties in both phases.
Generated header, source and symbol dependency digests matched Stage 8 for
all 109 CoreDObject and Engine headers. Reports are under `Build/DHTStage9/`.
Both targets built successfully with Win64-Debug-DurinEditor.

Stage 8 tested `c73c5099b` plus this commit's parser changes. Twelve added
diagnostic cases passed before and after the refactor in both parser phases.
The final DHT Python suite passed 597 cases with two Windows symlink skips.
Generated header, source and symbol dependency digests matched Stage 7 for
all 109 CoreDObject and Engine headers. Reports are under `Build/DHTStage8/`.
Both targets built successfully with Win64-Debug-DurinEditor.

Stage 7 tested `d4ea0afc8` plus this commit's writer changes. The full DHT
Python suite passed 584 cases with two Windows symlink skips. New coverage
checks mixed-type definition and registration order and struct-only output.
Generated header, source and symbol dependency digests matched Stage 6 for
all 109 CoreDObject and Engine headers. Reports are under `Build/DHTStage7/`.
Both targets built successfully with Win64-Debug-DurinEditor.

Stage 6 tested `9aa13a67b` plus this commit's changes. Four new cases
failed before the fix. The final DHT Python suite passed 582 cases with
two Windows symlink skips. The nested vector test observed one split per
distinct template spelling. Fresh generated header, source and symbol
dependency digests matched the pre-stage revision for all 109 CoreDObject
and Engine headers. Reports are under `Build/DHTStage6/`. The
Win64-Debug-DurinEditor build regenerated both modules successfully.

Stage 5 tested `540534c54` plus this commit's DHT changes using the Stage 0
environment. The full DHT Python suite passed 576 cases. The same two Windows
symlink cases skipped. Tests prevented property construction and layout
queries during export, compared diagnostic phases, and regenerated an
eight-header consumer from a separate producer export. Serial and two-worker
cold runs produced byte-identical exports and generated files.

The Win64-Debug-DurinEditor build regenerated both modules. After sandboxed
MSVC reported C1902, the same DevTool selection outside the sandbox compiled
and linked CoreDObject and Engine. All 109 generated header, source and
dependency digests matched Stage 4. Published C++ text matched fresh generation
after newline normalization. Three rounds per benchmark header and both
canonical module exports matched Stage 0. Reports are under `Build/DHTStage5/`.

The raw Engine export digest changed after regeneration. Sorting only the
function-summary JSON keys for AActor and DPointLightComponent reproduced
the Stage 0 file hash. This ordering difference can invalidate the module
cache even though the exported data is identical. Stage 5 preserves the
existing serialization policy.

Stage 4 tested `b5fa06b9a` plus this commit's DHT changes in the Stage 0
environment. The full DHT Python suite passed 570 cases with the same two
symlink skips. Direct writer tests replace the original spellings after
resolution and verify nested enum-key maps, arrays, raw pointers and all
three object wrappers. A separate case checks that a global target keeps
its identity when a nearer class has the same short name.

All 109 CoreDObject and Engine headers matched Stage 3 generated header,
source and dependency digests. Three benchmark rounds per selected header,
the input manifest and both canonical exports matched Stage 0. Reports are
under `Build/DHTStage4/`. Native producer and consumer validation remains
part of Stage 5.

Stage 3 tested `42b0d7ddf` plus this commit's parser and fixture changes
in the Stage 0 environment. The DHT Python suite passed 565 cases with the
same two symlink skips. New cases verify single construction and annotation,
disagreement before metadata validation, direct record scope, array recovery
and same-line declarations. The Stage 0 recovery failure came from using
rewritten Clang columns in original text. Record lookup now uses original
source order, including for `GENERATED_BODY`. Recovery rejects unevaluated
array extents when Clang supplies no field, since assuming a scalar would
produce the wrong layout.

Three rounds per benchmark header matched the Stage 0 generated and dependency
digests. Both canonical exports and the input manifest also matched. As an
additional check, regenerating all 109 CoreDObject and Engine headers with
the Stage 2 and Stage 3 parsers on identical inputs produced matching header,
source and dependency digests. This comparison used fresh generation because
the local `CollisionTypes.gen.h` had a stale body line. Reports are under
`Build/DHTStage3/`.

Stage 2 tested `c5c5deea9` plus this commit's DHT changes in the Stage 0
environment. The full DHT Python suite passed 557 cases including spawned
workers, with the same two symlink skips. Tests verified cold and warm runs,
v2 cache rejection with output ownership retained, damaged record isolation,
repair of missing and corrupt files without parsing, single-header edits and
module-wide invalidation when a nearer export changes lookup.
Three rounds per baseline header matched all Stage 0 generated and dependency
digests. The input manifest and both canonical module exports matched byte
for byte. Reports are under `Build/DHTStage2/`. Dependency collection now
runs outside the timed interval, so use these results for output equivalence
only when comparing against earlier stages.

Stage 1 tested `cd15c72e1` plus the DHT changes in this commit using the
Stage 0 environment. The full DHT Python suite passed 555 cases with the
same two symlink skips. Tests cover diagnostic text and phase, mixed alias
precedence, recovered field order and nested map declaration and definition
order. Three uncached rounds for each of the five baseline headers matched
all generated header, source and dependency digests. The input manifest and
strict canonical exports for all 109 CoreDObject and Engine headers matched
Stage 0 byte for byte. Reports are under `Build/DHTStage1/`.

## Goal

Give each reflected field one construction path and each type reference one
authoritative resolution. Writers consume resolved data. Keep module exports
separate from generation so dependent modules can resolve names without
parsing dependency headers.

Work in `Engine/Source/Programs/DurinHeaderTool/`. Preserve the hermetic Clang
context, source locations, active preprocessor branches, namespace identity,
target-compiler layout expressions and registration order described in
[Reflection generation](../../../Development/Tooling/ReflectionGeneration.md).
Keep public macros, runtime APIs, export format, worker scheduling and output
publication unchanged. Only the private reflection cache format may change.

## Implementation Stages

### Stage 0: Establish a reproducible baseline

Start from the unmodified generator. Establish which behavior each later
stage must preserve.

- [x] Record the revision, Python and libclang identities, platform, variant,
      selected headers and export inputs. Use the
      [lexical context benchmark](../../../../Engine/Source/Programs/DurinHeaderTool/benchmarks/README.md)
      to capture generated header, source and dependency digests. Capture
      canonical module exports separately. Keep raw reports under `Build/`.
- [x] Map existing DHT tests to the gates below. Add missing fixtures for
      mixed AST and source recovery, diagnostic locations and export-only
      failures. Record field order and the phase reporting each error.
- [x] Verify repeat runs agree on the same inputs. Record any existing
      failures separately before using the baseline for comparison.

#### Baseline evidence

Generator revision `7de7af98ad57028f77ef689e98a50327a8f7a46b`, Windows 11
build 26300, Win64/DurinEditor, CPython 3.13.7 x64, libclang 18.1.1.
Native DLL SHA-256 `b13ec96d9a036d6c6c36dd09e00415ead7acc7fcfd40e721bf33ea86b3490f9d`.
Reports live under ignored `Build/DHTStage0/`. Reproduce with the benchmark's
default Engine selection, three rounds per invocation, then compare
`repeat.json` against `baseline.json`. All six samples per header agreed.
The table gives SHA-256 prefixes for identifying the full report entries.

| Engine header under Public/ | Generated header | Generated source | Dependencies |
| --- | --- | --- | --- |
| Materials/MaterialExpression.h | de4292313ae73d9f | 0b247f7d79c2e6d6 | 0a0f5fa037321cb1 |
| Materials/MaterialExpressionIO.h | 63d020ef70126a06 | 7ba5f27470d66aaa | 345a90c47ba1f9c9 |
| Materials/MaterialExpressionArithmetic.h | 12b142e9114a89f9 | 847965ec7d7f57d1 | a72f034c91311e86 |
| StaticMesh/StaticMesh.h | f95c132b02b12759 | 07c0084b7a0c3ed4 | 44ed52deaf86b830 |
| Components/PointLightComponent.h | 63f47fc63a8d7d36 | 1bd5fb5d60812966 | 08532a2bf3fbe5e9 |

Two uncached export passes extracted every configured header, resolved each
module strictly against its dependencies, and matched the published JSON.
`inputs1.json` and `inputs2.json` record identical header and export hashes.
Canonical exports use UTF-8 Python `json.dumps` with sorted keys and compact
separators over SchemaVersion, Module and Symbols using each symbol's `to_json`.

| Module | Headers | Symbols | Canonical SHA-256 |
| --- | ---: | ---: | --- |
| CoreDObject | 2 | 8 | `87b3d852c76455275d8de8d1249cb479d2c641346aabbfeedb7d7fa7bca6f8ea` |
| Engine | 107 | 287 | `ad749c68516a492acd31d150244e700a472e64fd030fd506f0091308f37583cc` |

The full DHT pytest suite passed 546 cases before and 551 after adding
`test_reflection_phases.py`. Both runs skipped two cases. Windows denied
symlink creation in the final run. The first attempt failed during shared
temporary-directory cleanup. Isolated pytest directories resolved it.

| Stage | DHT test files and observed boundaries |
| --- | --- |
| 1 | `test_reflection_property.py`, `test_reflection_writer.py` and the new phase tests cover wrappers, nested emission and class/struct order. |
| 2 | `test_phase_state.py` covers corrupt records and changed exports despite unchanged bindings. `test_worker_context.py` exercises spawned workers. Verify repair explicitly in Stage 2. |
| 3 | `test_reflection_annotation.py` and phase tests cover locations and recovery. Omitting the middle Clang cursor yields First, Last, Missing for both records. |
| 4 | `test_reflection_namespace.py`, `test_reflection_function.py` and writer tests cover qualified lookup, dependency snapshots and generated references. |
| 5 | Phase tests pin InvalidFlag to header export (DHT-PROP001, line 5), AMissing to strict module export (Public/Phases.h, AChild), and IncludedAlias to reflection (line 5). |

Existing limitation observed while varying the fixtures: placing the marker
and record declaration on the same line lost the simulated missing field
and suppressed the unknown-alias error in these examples. The passing recovery
fixtures use separate lines. Investigate this distinction before changing
source matching in Stage 3. No generator behavior changed in Stage 0.

### Stage 1: Share record and property traversal

After Stage 0, consolidate repeated control flow without changing how a field
is selected.

- [x] Extract the shared class and struct field collection, source merge,
      name deduplication, legacy-name and deprecation checks in
      `reflection_parser.py`. Keep constructor, function and script rules
      with their respective owners.
- [x] Drive soft and weak pointer alias and spelling checks from the existing
      wrapper policies. Preserve diagnostic codes, precedence and per-header
      alias scanning. Retire redundant forwarding functions and migrate callers.
- [x] Add ordered child iteration to `ReflectedPropertyInfo`. Reuse it for
      resolution, dependency and helper collection. Emit declarations and
      definitions in child-before-parent order, keeping map keys before values.
- [x] Pass class/struct, wrapper, nested container and writer fixtures.
      Compare generated bytes and diagnostics with Stage 0.

### Stage 2: Remove unused reflection cache snapshots

After Stage 0, align persisted data with the active invalidation rule.
An added symbol can shadow an earlier unqualified lookup while every
previously selected symbol remains unchanged.

- [x] Keep module-wide regeneration on dependency export digest changes and
      per-header reuse for isolated header edits. Cover both cases, including
      a new nearer symbol that changes lookup.
- [x] Remove `ResolvedSymbolDependencies` from normal generation, worker
      results and persisted reflection records. Compute snapshots on demand
      for tests and the benchmark from the same resolved model. Preserve the
      dependency digest comparison without reparsing headers.
- [x] Version the reflection state and verify old records cause a safe cache
      miss. Test cold generation, warm reuse, damaged records and missing or
      corrupted output repair. Verify valid cached text repairs outputs
      without invoking Clang.
- [x] Correct the invalidation description in the
      [build system contract](../../../Development/Build/BuildSystem.md). Confirm
      phase-state and worker tests pass and baseline digests still match.

### Stage 3: Construct each property once

After Stage 1, replace the competing property constructors in
`property_parser.py` with a shared field construction path.

- [x] Collect the annotation, original spelling, location, array dimensions
      and optional AST evidence for a field. Match source occurrences within
      their declaring record. Retain recovery when Clang omits a field.
- [x] Compare source and AST identities before selecting the type. Preserve
      explicit container constraints, alias rejection and target-side
      `sizeof` expressions. Apply flags and metadata once to the chosen field.
- [x] Remove redundant construction and fallback branches. Verify one result
      per field, matching baseline order for mixed recovery, stable diagnostics
      for disagreement and unsupported types, and unchanged generated bytes.

### Stage 4: Resolve property types before writing C++

After Stage 3, make the resolved property model sufficient for emission.

- [x] Extend the existing model with final C++ spelling and resolved symbol
      identity where needed. Keep raw spelling for diagnostics. Reuse child
      properties for container arguments and avoid a second parallel type tree.
- [x] Centralize namespace lookup and C++ spelling in the resolution path.
      Remove writer imports from `property_parser` and repeated interpretation
      of raw template strings. Retain helper lookup by resolved identity.
- [x] Exercise writers directly with resolved fixtures. Check global and
      nested names, same short names, enum map keys, pointer wrappers and
      nested layouts. Require identical generated bytes and dependency digests.

### Stage 5: Narrow export work and verify integration

After Stages 1–4, share declaration discovery across both phases and constrain
the work performed by `export_mode`.

- [x] Keep type and namespace identity, base classes, API markers, enum
      representation and function signatures, modifiers and defaults in the
      export path. Skip full property construction where Stage 0 shows it
      contributes no required diagnostic. Share validation that must run early.
- [x] Verify export-only fixtures avoid unnecessary property construction.
      Compare canonical exports and error phases, then regenerate a dependent
      module using those exports. Check serial and worker output equivalence.
- [x] Run the DHT Python suite and repeat the Stage 0 comparisons on final
      inputs. Build the selected reflected producer and consumer to verify
      generated C++ compilation and linkage across module boundaries. Follow
      [build guidance](../../../Agents/BuildAndRun.md) and
      [test guidance](../../../Agents/Testing.md#choose-execution).
- [x] Record tested revisions, selections, comparison results and any reused
      evidence in Current Status. Update lasting contracts in their owning
      documents and validate the plan before marking it complete.

### Stage 6: Unify property type parsing and recursive validation

- [x] Share template decomposition and validate raw arguments during type
      classification. Keep independent Clang evidence and alias diagnostics.
- [x] Cover nested qualifiers and whitespace before template arguments in
      export and full parsing.
- [x] Run the DHT suite, compare generated files and symbol dependencies
      against the pre-stage revision, and build CoreDObject and Engine.

### Stage 7: Separate class definitions and unify source emission

- [x] Emit enum, struct and class definitions through dedicated functions.
      Share property tables and legacy names while preserving type-specific code.
- [x] Verify namespace, definition and registration order in writer tests.
- [x] Run the DHT suite, compare all CoreDObject and Engine generated files
      and dependencies with Stage 6, and build both targets.

### Stage 8: Consolidate property metadata parsing

- [x] Share annotation key and value parsing. Derive simple metadata handling
      from field tables and keep type, flag and range constraints explicit.
- [x] Cover diagnostic precedence, extension conflicts and numeric bounds
      across export and full parsing.
- [x] Run the DHT suite, compare CoreDObject and Engine generated files and
      dependencies with Stage 7, and build both targets.

### Stage 9: Remove redundant reflection fields and test-only paths

- [x] Remove property spelling and element size from the resolved model,
      skip property size queries and keep absolute header paths local to parsing.
- [x] Use structured generated symbols and resolve fixture exports with
      explicit dependencies through the same strict path as module builds.
- [x] Run the DHT suite, compare CoreDObject and Engine generated files and
      dependencies with Stage 8, and build both targets.

### Stage 10: Narrow cross-module reflection exports

- [x] Remove IsAbstract, UnderlyingKind, UnderlyingSize and function Defaults
      from exports. Version public and cached raw symbols together.
- [x] Verify a default-only edit updates the producer's generated table and
      preserves the consumer cache. Keep signature changes observable.
- [x] Run the DHT suite, build CoreDObject and Engine, compare generated C++
      with Stage 9 and verify only the intended export fields changed.

### Stage 11: Move dependency snapshots out of the production resolver

- [x] Share snapshot collection between tests and the lexical benchmark.
      Remove snapshot-only traversal and serialization from production.
- [x] Run the DHT suite and compare generated C++ and dependency digests
      against Stage 10 for CoreDObject, Engine and the benchmark selection.
- [x] Verify production generation is independent of the snapshot helper
      and build CoreDObject and Engine.

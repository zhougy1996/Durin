# DHT Lightweight Export Plan

Summary: Reduce DHT Export parsing cost through direct declaration extraction, single-scan annotation rewriting and bounded support for conditional compilation.

Last reviewed: 2026-12-18

Status: Archived
Completed: 2026-12-18

## Current Status

Stages 0–8 completed on 2026-12-18. The default Export reader handled
all 178 Win64 Editor and 127 Game headers without a Clang parse. Keep
whole-header fallback for supported overloads, platform conditions and
diagnostics outside the current workspace. Full Reflection still uses
Clang. The shared function type parser can run without Clang bindings.

On 2026-12-18 the project owner made timings advisory because hardware
and CPU load vary. Stage 0 thresholds describe the historical rollout.
Final acceptance required parity, safe fallback and cache isolation.

## Goal

Reduce cold and incremental DHT wall time by avoiding translation units during
Export where the scanner can account for the entire header. Keep Clang for full
Reflection. Preserve the [export and cache contracts](../../../Development/Tooling/ReflectionGeneration.md#export-files)
and the [function inheritance rules](../../../Runtime/ObjectSystem/FunctionReflection.md).
Keep CoreDObject, generated C++ interfaces and the export schema unchanged.

## Design

- Reuse the original source snapshot, lexical scanner and location mapping.
  Add a bounded declaration reader at the header export extraction boundary.
  Produce the same unresolved symbols as the existing extractor. Keep one
  module resolver, canonical serializer and cache path.
- Accept a header only after matching every relevant marker to a supported
  declaration and confirming scope boundaries. On ambiguity, discard all
  provisional symbols and call the existing Clang extractor once on the original
  header. Distinguish an unsupported header from a valid empty result. Propagate
  real errors. Never retry arbitrary exceptions as successful empty exports.
- Stage 5 narrows the original blanket fallback for directives. Select only
  branches whose complete condition is known from the existing DHT inputs.
  Leave general expressions, macro expansion and complex C++ grammar to Clang.
  Preserve preprocessor dependency diagnostics and the shared cache path.
- Follow the [current phase boundary](../../../Development/Tooling/ReflectionGeneration.md#export-files).
  Both Export paths check declaration structure, inheritance and signatures.
  Reflection owns field and metadata validation and runtime defaults. Earlier
  diagnostic inventories describe the revisions measured at those stages.

## Implementation Stages

### Stage 0: Establish parity fixtures and a performance baseline

- [x] Trace standalone Export, generation and cache publication. Inventory
  current negative tests by phase, including metadata, unsupported macros,
  duplicate symbols and annotated overrides. Record which diagnostics must
  precede export publication. Preserve existing behavior by default.
- [x] Capture per-header unresolved symbols, canonical module export bytes,
  generated files and failure locations using the current implementation.
  Include CoreDObject, Engine and representative downstream inheritance.
  Count headers with conditionals, functions and complex declarations, including
  overlaps. Estimate eligible work by elapsed time as well as file count.
- [x] Measure Win64 DurinEditor with fixed inputs and worker counts. Separate
  serial uncached extraction from normal parallel generation. Compare cold,
  warm no-op, property-only edit and exported signature edit runs. Measure
  source rewriting, Clang parsing and remaining extraction without double
  counting nested timers. Record revision, tools, modules, cache setup, repeated
  samples, median and spread. Keep retrievable raw data under ignored `Build/`.
- [x] Before implementation, set minimum useful end-to-end improvement and
  regression tolerances from observed variation. Proceed with direct extraction
  only if eligible work can plausibly clear that threshold. Record the decision
  and reproducible comparison procedure here.

#### Stage 0 evidence and reproduction

Use the repository Python from the checkout root with
[`benchmarks/lightweight_export.py`](../../../../Engine/Source/Programs/DurinHeaderTool/benchmarks/lightweight_export.py).
Each invocation requires a new output directory. Baseline arguments were
`serial Build/DHTLightweight/serial --rounds 3`,
`pipeline Build/DHTLightweight/parallel --rounds 5` and
`diagnostics Build/DHTLightweight/diagnostics`. Raw samples and snapshots
are local ignored artifacts. Recreate them from the tested revision with the
same benchmark if unavailable. Windows 11 build 26300, Python 3.13.7,
libclang 18.1.1 (DLL SHA-256 `b13ec96d9a036d6c6c36dd09e00415ead7acc7fcfd40e721bf33ea86b3490f9d`),
Win64 DurinEditor. The three modules cover DObject → DSubsystem →
DDynamicSubsystem → DEditorSubsystem across CoreDObject, Engine and DurinEd.

Serial extraction warmed four headers then bypassed phase caches. Each
`serial-*.json` row holds rewrite, Index.parse and remaining seconds, in order.
The remainder includes AST access. Median total was 6.269 s (6.163–6.489).
Component medians were 0.940 s (0.934–0.954), 3.791 s (3.720–3.897) and
1.544 s (1.503–1.638). Component medians need not sum to the total median.

| Exclusive lexical group | Headers | Median serial seconds |
| --- | ---: | ---: |
| Simple candidate | 70 | 3.212 |
| Conditional only | 43 | 2.446 |
| DFUNCTION only | 4 | 0.271 |
| Complex only | 6 | 0.260 |
| All three flags | 1 | 0.086 |

Other intersections were empty. `inputs.json` records SHA-256 and group per
header. Complex includes local defines, missing markers or declaration prefixes
outside the simple name and single-base pattern. These are screening estimates.
The reader still has to verify scopes, metadata and unsupported constructs.

The pipeline uses isolated copies of Engine project/module descriptors and
reflected headers. Time the production Export then Reflection generators per
module in dependency order, excluding setup, CLI startup, fixture writes and
snapshot checks. Worker cap four gives 1/4/2 workers for 2/107/15 cold headers.
Start each round with empty DHT state, reuse it for warm and property runs,
then restore and regenerate the baseline before the signature edit. OS file
caches remain warm. Each `pipeline-*.json` records individual phase seconds.

| Scenario | Median total seconds | Min–max | Median Export seconds |
| --- | ---: | ---: | ---: |
| Cold DHT state | 12.972 | 12.213–13.136 | 4.553 |
| Warm no-op | 0.330 | 0.324–0.338 | 0.089 |
| Actor tick category | 0.536 | 0.524–0.599 | 0.183 |
| GetActorLabel return type | 7.324 | 6.872–8.045 | 0.205 |

Compare `inputs.json`, serial and cold `raw.json`, each scenario's `raw.json`
and `files.json`, and `diagnostics.json` byte for byte against the reference.
The file manifests hash three exports and 251 generated files. All rounds
matched, including serial versus parallel raw symbols. Warm reproduced cold.
The category changed only `Actor.gen.cpp`. The return type changed that file,
Engine's export and Actor's raw symbols. Reflection dominated the signature
edit, so direct extraction alone has limited leverage there.

#### Diagnostic boundaries

The CLI locks a module per invocation. Export reuses current header symbols or
calls the extraction worker, merges in descriptor order and resolves against
dependency exports. It writes the export, hashes the published bytes and then
saves raw state. Reflection separately checks dependencies and output integrity,
renders or rematerializes files, records state and cleans stale outputs.
Keep all existing Export failures before publication. No deferrals approved.

| Phase | Existing coverage and observed behavior |
| --- | --- |
| Source and extraction | `test_preprocessor_context`, `test_reflection_annotation` and `test_reflection_phases` cover unknown conditions, invalid metadata and field constraints. The probe rejected UNKNOWN_SWITCH at line 1 and InvalidFlag at field line 4. |
| Export resolution | `test_reflection_phases` and `test_reflection_function` cover missing bases and transitive reannotation. AMissing identifies Child.h without a line. Repeated Run identifies both declarations at line 5. All four failed exports preserved the prior export and state bytes. |
| Duplicates | Reflected overloads fail in function parsing. `test_phase_state` checks generated filename collisions. Neither checks duplicate qualified types across headers. The probe found the later Child.h wins for ABase. Record this gap separately and preserve ordering in this refactor. |
| Reflection | IncludedAlias passed Export and failed at property line 4. Function tests also cover hiding and incompatible unannotated overrides with ancestor symbols available. |

All 265 tests in those five Python test modules passed. The isolated probes
exercise the actual phase writers. No native interfaces changed.

#### Decision gates

The 58 Engine and 12 DurinEd candidates account for 51% of serial time.
Dividing their measured costs by the respective worker counts gives roughly
0.96 s of cold work per round before scanner cost and scheduling effects.
This justifies prototyping against a 5% cold target (about 0.65 s). The four
function-only headers offer just 0.27 s serial. Reuse existing helpers and
retain fallback if Stage 2 would require substantial new grammar.

For rollout alternate baseline and candidate on the same host for at least
five paired pipeline rounds with identical inputs and worker settings.
Require at least 5% median paired cold improvement and four wins per five
pairs. Limit median regressions to 5% warm and 10% for each edit, reflecting
the wider edit ranges. Repeat borderline results with more pairs. Require
parity independently of speed and measure Stage 3 separately.

### Stage 1: Extract simple type declarations without Clang

Depends on the Stage 0 fixtures and feasibility decision.

- [x] Implement a candidate extractor exercised by tests and benchmarks first.
  Recognize named and inline namespaces, API macros, simple DCLASS bases,
  DSTRUCT and DENUM declarations with supported scoped and underlying forms.
  Preserve header identity, namespace paths and unresolved name spelling.
- [x] Track balanced scopes and ignore markers inside comments, literals and
  raw strings. Fall back for conditional directives, uncertain macro effects,
  ambiguous bases, unsupported nesting and any DFUNCTION. Include a mixed
  header whose last declaration forces fallback after earlier valid symbols.
- [x] Prove exact symbol and diagnostic parity on the supported fixtures.
  Verify zero Clang parses on accepted headers and one export parse on
  fallback. Report coverage, fallback reasons and time saved on the corpus.

**Stage 1 evidence.** On `2dc7edaa8` plus Stage 1 the 17 differential tests
passed, including zero Clang calls for direct reads and exactly one for late
fallback. Preprocessing and annotation errors can precede any Clang call.
Repeat Stage 0 serial runs in fresh `Build/DHTLightweight/stage1/baseline` and
`candidate` directories, adding `--candidate` to the latter. Three rounds
matched the Stage 0 raw bytes for all 124 headers. Median extraction fell
from 6.007 s to 3.998 s (33%). The 57 direct reads left 44 directive, seven
metadata, six declaration, four macro, three function and one each struct,
field and DMETA fallbacks. Reasons record the first blocker. No extrapolation
to parallel generation is assumed.

### Stage 2: Support reflected function declarations

Depends on Stage 1. Use the completed [DFUNCTION simplification](DFunctionSimplification.md)
as background for the current signature and inheritance behavior.

- [x] Read supported DFUNCTION declarations and preserve name, source line,
  virtual and final flags and the canonical signature. Reuse shared type and
  metadata handling. Leave named type resolution and override validation with
  the existing resolver. Skip balanced default expressions without exporting
  them. Fall back when token boundaries or semantics are uncertain.
- [x] Compare qualified types, references, const methods, overrides, ordinary
  overload siblings, multiline defaults and invalid annotations. Include
  cross-module base changes and rejected DFUNCTION use on DSTRUCT.
- [x] Require identical resolved exports, generated bindings and diagnostics.
  Report added coverage and cost over Stage 1. Keep complex forms on Clang
  when supporting them would duplicate C++ semantics.

**Stage 2 evidence.** On `1d0365cf8` plus Stage 2 all 20 differential
tests passed. The reader uses shared function metadata, value parsing and
signature validation. It leaves overload sets, complex declarators and
uncertain defaults on Clang. Repeat the three Stage 0 modes with
`--candidate` under `Build/DHTLightweight/stage2/{serial,diagnostics,pipeline}`
using 3/1/1 rounds respectively. All nine reference snapshots matched.
Direct coverage rose from 57 to 59 of 124. Median serial Actor.h extraction
fell from 87.81 to 12.03 ms and AssetEditorSubsystem.h from 63.70 to 6.48 ms.
PointLightComponent.h reached metadata fallback (42.18 to 52.92 ms).
Whole-corpus serial median rose from 3.998 to 4.671 s across unpaired
runs with substantial variation. No whole-pipeline speedup is inferred.

### Stage 3: Rewrite Clang annotations in one scan

Independent after Stage 0. Measure this change separately so fallback and full
Reflection gains remain distinguishable from direct extraction gains.

- [x] Replace the seven sequential marker searches with one traversal of the
  original snapshot. Collect non-overlapping edits for include removal and
  marker replacements, then assemble the output once. Reuse payload validators
  and retain original locations, DMETA identifiers and multiline padding.
- [x] Compare rewritten text, marker associations and diagnostics for CRLF,
  adjacent markers, comments, strings, directives, multiline payloads, skipped
  branches and malformed input. Review any column or diagnostic ordering
  differences explicitly. Preserve generated output and source locations.
- [x] Run the lexical benchmark and measure rewrite time on the same corpus.
  Remove redundant scans and snapshot rebuilding after parity is established.

**Stage 3 evidence.** On `30c7889ee` plus Stage 3 the full DHT suite
passed (635 passed, two skipped). The original snapshot now supplies include
and marker edits, DMETA coordinates and DFUNCTION lines. Clang skipped ranges
filter those lines. The old validation order is retained. Adjacent markers of
different kinds now use original columns even after earlier replacements.
Include examples in comments and raw strings stay intact. These deliberate
edge-case corrections advance the parser cache context to v21.

All 124 rewritten texts and DMETA maps matched the previous implementation.
Five alternating passes over the same prepared contexts reduced median rewrite
time from 938 ms to 41 ms. Default `lexical_context.py` runs (three rounds)
matched all generated header, source and dependency digests. Scanner counts
fell by three or four per header. Raw data is in
`Build/DHTLightweight/stage3/{before,after,rewrite}.json`. To reproduce the
rewrite probe, retain the previous annotation module, construct each header
context once outside timing and call each version of `_make_dht_parse_source`
with that context, alternating order across rounds.

### Stage 4: Validate integration and select the default

Depends on the results of Stages 1–3. Evaluate each optimization separately
and together against the Stage 0 baseline.

- [x] Compare both extractors across workspace reflection headers and supported
  editor and game variants. Exercise target-specific branches through fallback.
  Require identical canonical exports and generated files, equivalent failures,
  and no partial cache publication. Keep the comparison harness in tests.
- [x] Verify cold and warm cache behavior, serial and parallel determinism,
  unchanged downstream exports after property or default-only edits, and
  correct invalidation after base or signature edits. Review parser cache
  identity separately from the public schema.
- [x] Run the DHT suite, lexical benchmark and Stage 0 timing matrix. Record
  coverage, fallback counts, end-to-end results and sample locations. Enable
  direct extraction by default only after parity and performance gates pass.
  If it falls short, retain the simpler Clang path and remove unused production
  code. Keep `export_mode` while any supported header needs Clang fallback.
- [x] Update [Reflection generation](../../../Development/Tooling/ReflectionGeneration.md)
  with the accepted behavior. Record final evidence and remaining limitations
  here using the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows for affected consumers.

#### Stage 4 evidence

Validated on `3463cfea1` plus Stage 4, with the same host, modules, workers
and DHT inputs as Stage 0. Raw artifacts live in `Build/DHTLightweight/`.
The default reads declarations first. `--clang-only` selects the reference
extractor in the benchmark, including its Windows workers. Earlier prototype
revisions used `--candidate` to opt in. Production has no comparison switch.

For the release check, run the three Stage 0 modes in fresh directories under
`release/{serial,diagnostics,pipeline}` with 3/1/1 rounds and run `workspace`
once each with `--variant DurinEditor` and `--variant DurinGame`. Workspace
generation walks active reflected modules in dependency order, reads the
projects in `Durin.dworkspace` and redirects all phase state to the selected
output directory. Compare raw projections and file manifests against the same
runs with the old parser and Clang-only extraction. For a live differential
check with the current rewriter use `--clang-only` in a fresh output directory.

| Win64 selection | Modules | Headers | Direct | Clang | Export and generated files |
| --- | ---: | ---: | ---: | ---: | ---: |
| CoreDObject, Engine, DurinEd | 3 | 124 | 59 | 65 | 254 |
| Editor workspace | 18 | 178 | 102 | 76 | 392 |
| Game workspace | 5 | 127 | 60 | 67 | 264 |

The workspace reference manifests are in `workspace/<variant>/old/outputs`.
Both variants matched every raw symbol and file digest. Editor and game
each fell back on 46 directive-bearing headers. Other first blockers were
declaration shape (12/5), metadata (10/9), macros (4/4), field shape (2/1),
struct inheritance (1/1) and DMETA (1/1). Target fixtures forced Clang for
Win64, Linux and macOS branches. Only Win64 was timed.

All nine Stage 0 snapshots matched. Serial median extraction was 3.189 s.
The differential tests caught previously missed `Deprecated` and `std::vector<bool>`
errors, method prefixes, unnamed multiword arguments, constructor names and
ambiguous repeated type names. These cases now use the Clang path. The
negative probes preserved both previous publication files. Both extractors
updated owner defaults without invalidating the consumer, while a changed
base or signature forced consumer revalidation. The existing duplicate-type
merge policy remains unchanged.

#### Timing and rollout

Each entry under `pairs/<round>/<case>` holds one isolated pipeline round.
Use the final benchmark script and fresh output roots. To restore the old
parser for `old` runs, put the `30c7889ee` copies of `annotation_rewriter.py`,
`clang_context.py` and `reflection_parser.py` first on the parser package
search path in the parent and spawned workers before importing the benchmark.
The local `paired.py` launcher used the copies in `stage3/parser`.
Use Clang-only extraction with that parser for the baseline and the final
default for the combined run. Alternate order each round. Compute the median
of per-pair relative savings for each scenario, with positive values denoting
less elapsed time.

Rounds 1–5 at `3463cfea1` ran old, direct only, rewrite only and both in
alternating forward and reverse order. Paired cold savings were 4.28%,
−0.22% and 5.67% respectively relative to old. Rewrite alone improved the
property edit by 10.69%. The combined path improved cold generation by 5.91%
over rewrite alone. Rounds 6–10 repeated old versus both after tightening
field validation. All five cold runs improved, with median savings of 5.83%.
Use the final production comparison below for acceptance.

Rounds 11–15 compared the integrated default against the original parser
with `--clang-only`. The table shows median seconds and the median of paired
relative savings. Each pipeline used `--rounds 1` per case.

| Scenario | Original | Default | Paired savings |
| --- | ---: | ---: | ---: |
| Cold | 11.033 | 10.391 | 5.98% |
| Cold Export subset | 3.678 | 3.030 | 17.68% |
| Warm no-op | 0.319 | 0.319 | 0.09% |
| Property edit | 0.527 | 0.443 | 16.01% |
| Signature edit | 6.536 | 6.469 | 1.18% |

All five cold pairs improved (4.83–8.07%). Both the 5% median requirement and
all regression limits passed. Enable direct extraction with whole-header
fallback. Keep `export_mode` for fallback. The signature edit still spends
most of its time in Reflection. These timings cover generator calls on this
machine and exclude native compilation and CLI startup.

The release lexical benchmark matched the Stage 3 reference digests across
all five headers. The final DHT Python suite passed 647 tests. Two unrelated
directory symlink cases in build configuration and plugin discovery skipped
because the Windows user lacks link privileges, including on isolated retry
outside the sandbox. No native build was needed given unchanged generated
bytes, public schema and runtime code. The implemented rules are in
[Reflection generation](../../../Development/Tooling/ReflectionGeneration.md).

### Stage 5: Select supported conditional branches during Export

Start from the post-Stage 4 validation change in `2958c3f68`. Reuse the
lexical context and preprocessor checks in `parser/clang_context.py` and
the reader in `extractors/declaration_reader.py`. Full Reflection continues
to use Clang's skipped ranges.

#### Scope from the workspace review

| Opening directive | Headers | Blocks |
| --- | ---: | ---: |
| `#if DURIN_WITH_EDITORONLY_DATA` | 43 | 128 |
| `#if DURIN_WITH_EDITOR` | 4 | 9 |
| `#ifdef _DHT_PARSER` | 1 | 1 |
| `#ifdef _DHT_EXPORTS_PARSER` | 1 | 1 |

Header counts overlap. The 139 blocks include three `#else` branches in
two files. None use nesting, `#elif`, compound conditions, platform tests
or local definitions. Of the 46 headers, 27 have no conditional reflection
markers, 13 conditionally declare only properties, and six conditionally
declare reflected types. The five headers with variant-dependent exports are
`AssetImportData.h`, `SceneAssetImportData.h`, `StaticMeshSource.h`,
`TextureSource.h` and `VolumeTextureData.h`. The sixth,
`MirrorExportTypes.h`, supplies intrinsic types in both Export variants.
Ignoring all directives would therefore produce incorrect exports.

An in-memory Win64 probe selected branches for the four forms, checked
nonblank source lines against Clang skipped ranges and compared each
successful direct read with the Clang symbol projection. These are coverage
estimates for the reviewed inputs. Actual routing and timing remain open.

| Variant | Headers | Current direct / fallback | Simulated direct / fallback | Fallbacks avoided |
| --- | ---: | ---: | ---: | ---: |
| DurinEditor | 178 | 114 / 64 | 155 / 23 | 41 |
| DurinGame | 127 | 71 / 56 | 113 / 14 | 42 |

#### Implementation and acceptance

- [x] Share effective macro values with Clang argument construction. Read
  editor and editor-only-data flags independently from the runtime variant.
  Keep the parser and Export-only definitions phase-specific. Distinguish
  a defined macro with value zero from an undefined macro.
- [x] Recognize the four observed forms, literal `#if 0` and `#if 1`, and
  exact `#ifdef` and `#ifndef` tests on those known names. Match the whole
  condition after handling comments. Use a small stack for parent activity,
  one optional `#else` and matching `#endif`. Ignore directive-like text in
  comments, strings and raw literals. Preserve offsets and newlines when
  masking directives and inactive text.
- [x] Preserve the unknown-dependency error on the original source. Send
  unsupported expressions, `#elif`, local `#define` or `#undef`, continuations
  and malformed stacks through the existing whole-header Clang path. Never
  publish provisional symbols or mistake a failed read for an empty export.
- [x] Add differential tests for the five variant-sensitive headers, intrinsic
  mirrors, `LightComponent.h`'s parser branch, nested inactive parents,
  zero-valued flags, conditional DFUNCTION line numbers, valid empty exports,
  malformed input and late fallback. Verify zero Clang parses on direct reads
  and one on fallback when preprocessing validation succeeds.
- [x] Run the DHT suite and the Stage 4 workspace comparison for both variants,
  default and `--clang-only`. Require identical raw projections, export bytes,
  generated files and applicable diagnostics. Verify cache isolation across
  variants and review parser context versioning. Record actual route counts,
  explain differences from the simulation and retain raw reports under
  `Build/`. Compare paired cold, warm and edit timings against the current
  default using the Stage 0 procedure before enabling the change.

#### Stage 5 evidence

Tested on `2a060576d` plus Stage 5, Win64, Core i7-12700, Python 3.13.7,
same libclang digest as Stage 0. The reader uses the dependency validator's
directive spans instead of a second regex to reject conditional headers.
It selects branches using the same definitions as Clang and preserves the
original source for diagnostics and fallback. Parser context v23 invalidates
earlier phase state. A shared-directory Editor → Game → Editor test verifies
empty and populated projections across variant switches.

| Workspace | Default before | Default after | Remaining Clang reasons | Files |
| --- | ---: | ---: | --- | ---: |
| DurinEditor | 114 / 64 | 155 / 23 | 13 declaration, 8 macro, 1 struct, 1 function | 392 |
| DurinGame | 71 / 56 | 113 / 14 | 6 declaration, 7 macro, 1 struct | 264 |

Counts are direct / Clang and match the simulation. The five Editor and four
Game headers still falling back among the 46 have other unsupported syntax.
The Stage 4 workspace procedure matched raw symbols and SHA-256 manifests
against `--clang-only`. Diagnostics matched byte for byte. The DHT Python
suite passed 692 tests with two Windows directory symlink privilege skips.
Raw reports under `Build/DHT5/` include `releaseE`, `releaseG`, `refE`,
`refG`, `releaseDiag`, `refdiag` and `release.txt`.

For timing, use the Stage 0 pipeline with one round per invocation and
alternate order over five pairs. The local `run.py` put the baseline
`declaration_reader.py` and `clang_context.py` first on their package paths
in parent and workers. In the initial `pairs/` run baseline cold times
ranged from 8.74 to 47.07 s. After adding fallback for C++23 conditional
alternatives, `final/` started with the new reader. Median paired savings
were 3.40% cold (four wins), 9.08% for cold Export alone, 6.42% warm,
−1.85% for a property edit and 0.84% for a signature edit. All three
snapshots matched within each pair. CPU load varied and was not controlled.
These samples describe this machine only. Enable selection based on parity
and the removal of redundant Clang work from 41 and 42 headers respectively.

### Stage 6: Skip verified non-reflection macros

Depends on the Stage 5 route inventory. The probe still hit
`ENUM_CLASS_FLAGS` in `Package.h`, `MaterialTypes.h` and the editor branch of
`MaterialExpression.h`, plus `DECLARE_MULTICAST_DELEGATE` in `MaterialInterface.h`.

- [x] Inspect definitions and all remaining call sites. Admit only exact
  macro names and invocation shapes proven to leave exported declarations,
  scopes and marker ownership unchanged. Reuse balanced delimiter scanning.
- [x] Test lookalike names, nested arguments, comments, missing delimiters,
  embedded markers and declarations following a skipped call. Keep fallback
  for unknown or ambiguous calls. Avoid a general macro expansion mechanism.
- [x] Repeat both workspace comparisons and record incremental coverage,
  time and newly exposed blockers. Keep only exceptions that simplify
  declaration handling and preserve parity.

#### Stage 6 evidence

Reviewed the operators in `Misc/EnumClassFlags.h` and the alias emitted
through `DURIN_DECLARE_MULTICAST_DELEGATE` in `Delegates/Delegate.h`.
All eight Stage 5 macro fallbacks in Editor and seven in Game use one
identifier. Six Editor and five Game headers now read directly. Keep
`BodySetupTypes.h` and `MaterialInterface.h` on Clang because the calls
omit semicolons. A differential fixture showed that an unterminated call
immediately before a reflected class can lose its method annotation.

The old uppercase token pattern overlooked the mixed-case suffix of
`DECLARE_MULTICAST_DELEGATE_OneParam`. This now triggers fallback in
`MaterialFunctionInterface.h` and inside the editor's `MaterialGraph.h`.
The net gain is four direct reads in each workspace. See
[Reflection generation](../../../Development/Tooling/ReflectionGeneration.md#export-files)
for the supported forms.

Validated Win64 at `b0259a14e` plus Stage 6. The DHT suite passed 712 tests
with two directory symlink permission skips. The Stage 4 workspace procedure
matched Stage 5's unchanged Clang-only reference for raw projections,
392 Editor and 264 Game file hashes, and diagnostics. Direct / fallback
counts were 159 / 19 and 117 / 10. Reports live under `Build/DHT6/` in
`finalE`, `finalG`, `finalDiag` and `suite.txt`.

For advisory timing, `times.py` measured serial uncached extraction of
the Stage 5 macro fallbacks plus newly routed headers. After warming each
reader once, five alternating pairs compared the saved Stage 5 reader
with Stage 6 and checked symbol equality. Median times fell from 326 to
190 ms for ten Editor headers and from 304 to 159 ms for eight Game
headers (`E-times.json`, `G-times.json`). These samples exclude Reflection
and worker startup.

### Stage 7: Review remaining declaration fallbacks

Depends on Stage 6. Begin with `StaticMesh.h` and its reflected base plus
collision interface, then classify all remaining blockers in both variants.

- [x] Separate genuine grammar requirements from incidental reader limits.
  Compare the raw base spelling, resolved ancestry and function summaries
  with Clang for each proposed extension. Per the 2026-12-18 project decision,
  only the first declared base participates in reflection. Require it to
  resolve as a reflected class and never search subsequent bases.
- [x] Support only unambiguous forms that reuse existing lookup and signature
  rules. Test qualified bases, multiple candidate bases, aliases, templates
  and unsupported methods. Retain fallback when correctness requires semantics
  the reader cannot establish.
- [x] Report the accepted changes or a documented no-change decision, paired
  measurements, parity results and remaining fallback reasons by variant.

#### Stage 7 evidence

At `358dbb12f` plus Stage 7, twelve Editor and five Game headers used
multiple class bases. Source lookup now uses the record boundary instead
of a six-line window. Clang can omit an unresolved first base during error
recovery. Preserve its written name so the resolver diagnoses it even if
a later base is reflected. Parser context v24 invalidates older projections.
See [Reflection generation](../../../Development/Tooling/ReflectionGeneration.md#export-files).

`StaticMesh.h` also needed the balanced body of `GetNormalizedSize`.
The reader reuses member scanning for inline definitions. It skips comments
before declarations in `VolumetricCloudComponent.h` and accepts the native
struct base in `TickFunction.h` without exporting a class ancestor.

| Win64 workspace | Direct / Clang before | Direct / Clang after | Files |
| --- | ---: | ---: | ---: |
| DurinEditor | 159 / 19 | 173 / 5 | 392 |
| DurinGame | 117 / 10 | 124 / 3 | 264 |

Both retain Stage 6 macro fallbacks in `MaterialFunctionInterface.h`,
`MaterialInterface.h` and `BodySetupTypes.h`. Editor also retains the
nested delegate in `MaterialGraph.h` and the container return signatures
in `EditorActorSubsystem.h`. Keep template and virtual base syntax,
unsupported methods and ambiguous macros on Clang.

The DHT suite passed 723 tests with two directory symlink permission skips.
Stage 4 workspace and diagnostic comparisons matched both Stage 6 and fresh
`--clang-only` runs byte for byte, including raw symbols, resolved exports
and generated files. Reports live in `Build/DHT7/` under `finalE`, `finalG`,
`finalrefE`, `finalrefG`, `finaldiag`, `finalrefDiag` and `suite.txt`.

For advisory timings, `times.py` launched a fresh process per reader,
using the Stage 6 copies of changed parser and reader modules for the
baseline. Each process warmed the affected headers once and compared
uncached serial projections with Stage 6. Over five alternating pairs,
median extraction time fell from 436 to 35 ms for the 14 Editor headers
and 220 to 22 ms for the seven Game headers (`times.json`). These samples
exclude worker startup and Reflection.

### Stage 8: Decide whether to retire Clang Export

Depends on the Stage 7 inventory. Removal applies only to Export. Clang
remains responsible for full Reflection.

On 2026-12-18 the project owner replaced the Stage 6 name allowlist with
a general rule for standalone non-reflection calls. Use balanced arguments
and preserve explicit marker ownership. Align the Clang boundary before
a marker when the preceding call omits its semicolon. This supersedes the
Stage 6 recovery behavior for those calls.

- [x] Verify generic macro handling in both workspaces and against negative
  fixtures before reassessing the remaining Clang dependency.
- [x] Audit the supported input contract, target-specific fixtures, negative
  tests and workspace coverage. Zero observed fallbacks alone cannot establish
  that every supported header and diagnostic is covered.
- [x] Retain whole-header fallback if any supported case needs it. Otherwise
  remove the production Clang Export entry point and obsolete `export_mode`
  branches, keeping a test reference where needed. Preserve intrinsic
  mirrors and standalone Export diagnostics. Record the decision and reasons.
- [x] Run the DHT suite, lexical benchmark, both workspace variants and paired
  timing matrix on final inputs. Verify serial and parallel determinism,
  safe cache behavior on failure and downstream invalidation. Summarize net
  benefits and limitations, update [Reflection generation](../../../Development/Tooling/ReflectionGeneration.md)
  and close the plan after the applicable gates pass.

#### Standalone macro verification

At `1f4959043` plus the generic macro change, the Stage 4 workspace
procedure matched both Stage 7 and fresh Clang-only runs for raw projections,
392 Editor and 264 Game file hashes, and the diagnostic corpus. Direct reads
increased from 173 to 177 of 178 Editor headers and from 124 to 127 of 127
Game headers. All four Stage 7 macro blockers now use the same rule.
Parser context v25 invalidates earlier state. In particular, an otherwise
standalone semicolonless call before a reflected declaration now preserves
the annotation on both paths. Local macro prefixes still use Clang.

The DHT suite passed 722 tests with two Windows directory symlink permission
skips. Three lexical rounds on the five default headers matched all output
and dependency digests. Both lexical runs used the isolated Stage 7 Editor
exports because the checkout's default intermediate directory held schema
v12. Reports under `Build/DHTMacros/` include `before.json`, `release.json`,
`release.txt`, `releaseE`, `releaseG`, `releaserefE`, `releaserefG`,
`releasediag` and `releaserefDiag`.

#### Function types and retirement decision

At `2d2a5ddec` plus the shared function type reader, direct Export parsed
all 11 methods in `EditorActorSubsystem.h`. Nested object arrays in return
types and const-reference parameters use the same representation as
Clang. The shared parser rejects trailing empty template arguments that
the previous template splitter silently discarded. The v26 parser context
invalidates prior state without changing the export schema.

Keep the whole-header fallback. Workspace coverage excludes valid
declarations such as ordinary overloads of a reflected method, `noexcept`
qualifiers and template calls in parameter defaults. Target fixtures for
Win64, Linux and macOS rely on Clang for `defined` and `#elif`. Negative
fixtures require specific diagnostics for static methods, templates,
anonymous namespaces and unattached annotations. Removing Clang would
narrow the supported contract. The standalone generator still imports
Clang bindings and uses the native library fingerprint in its cache.
[Reflection generation](../../../Development/Tooling/ReflectionGeneration.md#export-files)
owns the implemented rules.

The final Win64 DHT Python suite passed 739 tests with two Windows
directory symlink privilege skips. Diagnostics matched the prior revision
and the Clang-only reference. Failed macro, base and override fixtures
preserved both published files. Cache tests covered cross-variant isolation,
owner-only default changes and dependent revalidation. Three lexical rounds
using the same isolated exports as the macro check matched the five
generated header, source and dependency digests.

| Win64 workspace | Headers | Direct | Clang | Export and generated files |
| --- | ---: | ---: | ---: | ---: |
| DurinEditor | 178 | 178 | 0 | 392 |
| DurinGame | 127 | 127 | 0 | 264 |

Both workspaces matched every raw projection and file digest from the
previous revision and fresh `--clang-only` runs. Only the route for
`EditorActorSubsystem.h` changed. Local reports under `Build/DHTTypes/`
include `final.txt`, `final.json`, `finalE`, `finalG`, `finalrefE`, `finalrefG`,
`finaldiag` and `finalrefDiag`. No native rebuild was required because the
generated bytes, runtime and public schema did not change.

#### Final paired pipeline

On the Stage 5 host, run the Stage 0 three-module pipeline at the final
revision with one round per process. Alternate which extractor runs first
over five pairs, beginning with `--clang-only`. Under `Build/DHTTypes/final/`,
each numbered directory contains `old` (Clang-only) and `new` (default)
reports. All ten runs matched each other for cold, property and signature
snapshots. Each cold parallel result matched the serial workspace subset
of 124 headers and 254 files. Warm generation and restoration after the
property edit reproduced the cold snapshot.

| Scenario | Clang-only median (s) | Default median (s) | Median paired savings |
| --- | ---: | ---: | ---: |
| Cold pipeline | 9.370 | 7.955 | 16.02% |
| Cold Export phases | 2.985 | 1.581 | 47.90% |
| Warm no-op | 0.342 | 0.332 | 4.34% |
| Property edit | 0.503 | 0.471 | 14.81% |
| Signature edit | 5.442 | 5.330 | 3.56% |

These samples compare the complete lightweight path with Clang-only Export.
They do not isolate the last header or predict performance on another host.

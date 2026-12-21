# DHT Source Cache Simplification and Optimization Plan

Summary: Reduce whole-module conversion work for isolated edits while keeping the shared source reader and full dependency validation.

Last reviewed: 2026-12-19

Status: Archived
Completed: 2026-12-19

## Current Status

All five stages are complete. Validation used the working tree based on
`3c75b7711`, Win64 Debug and Python 3.13.7. See
`Build/DHTSourceCache/Stage5/Final/` for final benchmark captures and the
parent directory for suite and DevTool logs.

### Stage 5 results

The architecture review added two correctness gates
before integration. Export must reject duplicate qualified names across module
headers and Reflection must consume canonical base identities without lexical
rebinding. The old duplicate-owner diagnostic recorded order-dependent behavior.

The review also relaxed two incidental contracts. Structural errors can end
the scan immediately and active annotations use source order, avoiding partial
fields and repeat scans to preserve the first error for multiply invalid input.
A warm Export may trust a matching checksummed bundle and public digest.
Individual record repair now occurs on demand during the next projection.
This removes eager decoding without changing public outputs or cache ownership.

The suite passed 849 tests with two Windows symlink permission skips.
Tests cover both header orders, inherited method shadowing, global base
references in generated C++, interrupted publication, reconstruction,
malformed public exports, individual record repair and a fixed v5 JSON
fixture. Eight diagnostics matched the unified reader Stage 8 baseline.
The ninth now rejects duplicate declarations with both header paths and
preserves the last successful publication.

Both workspace captures matched the same baseline for inputs, raw projections,
models and public bytes. DurinEditor covered 18 modules, 178 headers and
392 files. DurinGame covered 5 modules, 127 headers and 264 files. Both
`Engine_DHT` builds parsed 107 Engine headers in Export and bound all 107
in Reflection with zero local reads. Public generated interfaces in both
workspaces and build dependencies were unchanged.

Three isolated DurinEditor rounds matched the baseline work lists, 124 raw
projections and 254 public files per snapshot, retaining timestamps for
unchanged outputs. Engine's first cold Export and Reflection bundles measured
454,127 and 1,614,037 bytes. The warm path still reads the JSON envelope.
Property edits still project the other 106 Engine headers. Avoiding that work
would require another cached representation or finer invalidation.

| Scenario | Engine Export decodes | Engine Reflection decodes | Three-module median (ms) |
| --- | ---: | ---: | ---: |
| Cold | 0 | 107 | 2259.29 |
| Warm | 0 | 0 | 406.24 |
| Property | 106 | 1 | 502.21 |
| Revert | 106 | 1 | 502.53 |
| Signature | 106 | 107 | 622.94 |

### Stage 4 results

The working tree on `d60a6407c` uses immutable named tuples for private
source records. The JSON writer accepts these arrays directly, eliminating
the recursive dataclass copy. The strict decoder still reconstructs typed
records and checks nested values and marker references. A declaration now
uses its header's identity and its annotation's payload. Only function
markers survive member scanning alongside the parsed fields and enumerators.
Public namespace and export models retain their existing representation.
Production code shrank by 18 lines across eight files.

On Win64 DurinEditor with Python 3.13.7, three pipeline rounds under
`Build/DHTSourceCache/Stage4/Pipeline/` matched Stage 1 work lists,
124 raw projections and 254 public files per snapshot. All unchanged
outputs retained timestamps. Engine cold conversion medians follow.
Encoding here measures preparation of the JSON values, excluding JSON
text generation. Bundle sizes are from the first cold round.

| Record layout | Export encode (ms) | Reflection decode (ms) | Export bundle (bytes) |
| --- | ---: | ---: | ---: |
| Stage 3 dataclasses | 25.50 | 26.74 | 509,931 |
| Stage 4 named tuples | 0.17 | 18.54 | 454,137 |

The local `Stage4/migrate.py` driver copied Stage 3's first final cache into
an isolated project with the matching signature edit. Ordinary generation
replaced v4 source records with v5 inside the same v6 Export envelope.
It parsed 124 headers once, then zero on the warm run. Both runs preserved
the contents and timestamps of all 254 files without local Reflection parsing.

The same driver alternated both codecs on 107 Engine headers for 12 measured
pairs after two warm-ups. Median conversion time including JSON writing and
reading fell from 55.81 to 27.92 ms. JSON writing alone took 5.49 and 6.04 ms
respectively. The serialized source map shrank from 491,813 to 436,008 bytes.
See `Stage4/paired.json` for per-run decode, encode, JSON write, JSON read and
total milliseconds. These measurements exclude filesystem and semantic work.

All 142 focused tests passed. The full DHT suite passed 845 tests with two
Windows symlink permission skips. The nine diagnostics and both workspace
captures matched the unified reader Stage 8 baseline for inputs, models,
raw projections and all 656 files across DurinEditor and DurinGame.

### Stage 3 results

On top of `f4562cb3f`, Reflection loads and checks the module Export bundle
once at the first binding request. Both commands check the header fingerprint
and use the same source decoder. Reflection constructs only the declarations
needed for the current header. Reading the envelope still processes all JSON.

Three Win64 DurinEditor rounds with Python 3.13.7 under
`Build/DHTSourceCache/Stage3/Pipeline/` produced these Engine conversion
counts and median timings.

| Scenario | Export decode | Export encode | Reflection decode | Reflection decode (ms) | Three-module pipeline (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 0 | 107 | 107 | 26.74 | 2215.61 |
| Warm | 107 | 0 | 0 | 0 | 381.28 |
| Property | 106 | 1 | 1 | 0.96 | 499.47 |
| Revert | 106 | 1 | 1 | 0.78 | 480.24 |
| Signature | 106 | 1 | 107 | 25.44 | 521.23 |

All pipeline medians increased relative to the earlier Stage 2 run.
An additional comparison alternated the two Reflection implementations
on identical Engine property edits and reverts, restoring the prior state
and Actor.gen.cpp before the second command in each pair. Stage 3 was
faster in nine of twelve pairs. The median paired saving was 82 ms.
Both versions produced identical state and Actor.gen.cpp bytes. The local
driver and samples are in `Build/DHTSourceCache/Stage3/paired.py` and
`paired.json` in the same directory. Timings vary with machine load.

Stage 1 work lists, source records, all 254 public files and 124 projections
per snapshot matched. Unchanged timestamps were preserved. Signature edits
rebound all 122 affected headers across Engine and DurinEd. The nine
diagnostics matched Stage 2 and the five lexical samples matched the
unified reader Stage 8 digests. The 53 phase-state tests covered warm
reuse and repair without bundle reads, mixed repair and editing, dependency
changes, local recovery and cleanup retry. The full DHT suite passed 837
tests with two Windows symlink permission skips.

### Stage 2 results

On top of `cb66530db`, Export now keeps the serialized values in its v6
bundle. Only freshly parsed headers call `SourceHeader.to_json()`. The
module JSON envelope still gets encoded and checksummed on publication.
Reuse checks context and fingerprints before decoding. Warm Export retains
record validation because an intact envelope can contain a malformed nested
record. Skipping that check would delay repair or require a second validator.

Three Win64 DurinEditor rounds with Python 3.13.7 under
`Build/DHTSourceCache/Stage2/Pipeline/` produced the following Engine
counts and median timings. Reflection still decodes the whole module on
an isolated edit.

| Scenario | Export decode | Export encode | Reflection decode | Export encode (ms) | Three-module pipeline (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 0 | 107 | 107 | 17.95 | 1529.11 |
| Warm | 107 | 0 | 0 | 0 | 249.94 |
| Property | 106 | 1 | 107 | 0.48 | 339.86 |
| Revert | 106 | 1 | 107 | 0.48 | 345.44 |
| Signature | 106 | 1 | 107 | 0.48 | 394.13 |

Stage 1 work lists and final serialized source values matched across all
three rounds. Each cold, property and signature snapshot matched all 254
public files and 124 raw projections. Unchanged outputs retained timestamps.
The nine diagnostics matched the unified reader Stage 8 capture. Failed
publication checks passed. All 52 phase-state tests passed, including
mixed records, empty declarations, removals, incompatible settings and
isolated repair. The DHT suite passed 836 tests with two Windows symlink
permission skips.

### Stage 1 baseline

The benchmark changed on top of
`75a7d2870`. Production code is unchanged. Win64, DurinEditor, Python 3.13.7
with the DHT test environment passed 835 tests. Two Windows symlink tests
skipped due to permissions.

Three isolated rounds under `Build/DHTSourceCache/Stage1/Pipeline/` agreed
on header identities and counts. The table shows Engine source conversions
as count / median milliseconds. The last column covers both commands in
all three modules. Conversion timers exclude JSON text processing, file I/O
and snapshot inspection. Command times include conversion work.

| Scenario | Export decode | Export encode | Reflection decode | Pipeline median (ms) |
| --- | ---: | ---: | ---: | ---: |
| Cold | 0 / 0 | 107 / 18.78 | 107 / 21.46 | 1511.88 |
| Warm | 107 / 20.22 | 0 / 0 | 0 / 0 | 248.15 |
| Property | 107 / 20.68 | 107 / 16.68 | 107 / 21.42 | 356.87 |
| Revert | 107 / 21.55 | 107 / 17.21 | 107 / 19.63 | 358.83 |
| Signature | 107 / 22.11 | 107 / 18.10 | 107 / 18.85 | 414.40 |

For the property edit, only Actor.h was parsed and rebound. Engine's first
round bundles measured 509,952 bytes for Export and 1,614,056 bytes for
Reflection. See `conversions.json` for header lists, `cache-samples-*.json`
for conversion times and bundle sizes, and `pipeline-*.json` for command times.
Reflection encoded no source records. Signature edits retained 122 semantic
checks and one source parse across the three modules.

Compared with `Build/DHTUnifiedSourceParsing/Stage8/Pipeline/`, `work.json`
matched exactly. Each cold, property and signature snapshot matched all 254
public files and 124 raw projections. Warm and revert reproduced cold bytes.
All unchanged public outputs retained their timestamps between adjacent runs.

## Goal

Keep one private, checksummed JSON bundle per phase and module. Export owns
source records. Reflection owns generated text and cleanup. Preserve the
[build contract](../../../Development/Build/BuildSystem.md#generated-metadata-flow)
and [reflection semantics](../../../Development/Tooling/ReflectionGeneration.md).
Keep the public export format, Ninja commands and single-process scheduling.

Reuse unchanged serialized values during Export. Construct source objects
only when needed in Reflection. Keep decoding and validation at a single
boundary. Preserve source identity checks, declaration order, diagnostics,
standalone fallback and recovery. A dependency change can shadow a name or
introduce a method, so rebind all affected headers even with a warm cache.
Avoid per-header files, secondary serialized projections and new dependencies.

## Validation

Run the [DHT benchmark](../../../../Engine/Source/Programs/DurinHeaderTool/benchmarks/lightweight_export.py)
from the checkout root with the DHT Python environment. Use fresh directories
under `Build/DHTSourceCache/Stage<N>/`. Run `pipeline <dir>/Pipeline --rounds 3`
for CoreDObject, Engine and DurinEd. Compare public bytes, raw projections,
work lists, conversion counts and output timestamps. Retain raw timing samples
under Build. Timings are informational across machines and CPU loads.
Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Run the DHT suite for each production change and targeted tests
for the changed boundaries. Execute stages in order.

## Implementation Stages

### Stage 1: Measure source record conversions

- [x] Instrument the isolated pipeline to distinguish per-header encoding and decoding in each command from source parsing, resolution and rendering. Exclude snapshot inspection.
- [x] Record conversion times, command times and bundle sizes for cold, warm, property, revert and signature runs. Check repeatability and unchanged output timestamps.
- [x] Compare public bytes, raw projections and work lists with the completed unified reader baseline. Record the measured scope of redundant conversions before changing production code.

### Stage 2: Reuse unchanged serialized records in Export

- [x] Keep the serialized source values in the private bundle and project symbols from validated temporary declarations. Reuse unchanged values directly when publishing.
- [x] Verify zero warm encodes and one encode for a single edited header. Cover empty headers, removals, malformed records, incompatible contexts and mixed fresh and reused declarations.
- [x] Evaluate avoiding warm Export decoding while retaining malformed-record recovery. Preserve export validation and publication order. Compare pipeline work, bytes and timestamps with Stage 1.

### Stage 3: Decode Reflection inputs on demand

- [x] Load the private bundle only for semantic work. Validate its envelope once and decode each needed source at most once. Share record validation with Export.
- [x] Verify zero decodes on warm reuse and generated-text repair, one on a property edit, and complete binding on dependency changes. Check missing, stale and corrupt records and read-only standalone recovery.
- [x] Preserve diagnostics and retryable cleanup. Compare pipeline work and outputs with Stage 1.

### Stage 4: Simplify the source representation

- [x] Evaluate direct JSON-compatible immutable tuples against the remaining dataclass codec after Stages 2 and 3. Measure cold conversion cost, cache size and code complexity.
- [x] Remove redundant fields or conversion helpers where justified. Keep the simpler verified representation and document the choice. Preserve strict decoding, immutability, unresolved spellings and source locations.
- [x] Test round trips and malformed nested values. Version any incompatible private change and verify migration through ordinary regeneration.

### Stage 5: Verify integration and document ownership

- [x] Verify canonical base lookup, duplicate rejection, phase-specific diagnostics, fixed private layout and lazy cache repair.
- [x] Run the DHT suite, pipeline, `diagnostics` and `workspace` for DurinEditor and DurinGame. Compare both variants with the unified reader baseline, accounting for input changes separately.
- [x] Exercise the two-command handoff using the Engine DHT target in both variants. Check interrupted publication, clean reconstruction and unchanged public outputs. Expand native coverage if generated interfaces or dependencies change.
- [x] Update owning documentation, remove transitional paths and record final counts, sizes, timings and remaining tradeoffs.

# Reflected Property Serialization and Duplication Plan

Summary: Simplify DuplicateRoots by sharing the reflected field walk and limiting metadata, validation and reference bookkeeping to their consumers.

Last reviewed: 2026-12-21

Status: Archived
Completed: 2026-12-21

## Current Status

All four stages are complete. [Stage 3 results](#stage-3-results) record
the final comparison and limitations. The final tested revision is based on
`d127266f5` with Git blobs `b155e8d60e6f6f3380a0a7771c795369e3369abf`
(Archive.cpp) and `f31fc0c1df021ad6701f63749b92557cdd04b33a`
(ReflectionTypeTests.cpp). After removing probes, all six targets under
[measurement and acceptance](#measurement-and-acceptance) and LevelMutationTests
passed together. Fault reports matched Stage 2 byte for byte. Coverage
includes repeated roots, cross-tree references, default components, authored
overrides, validation, deferred callbacks, retirement, rollback and publication.
See the [earlier PIE measurements](WorldSceneAndPIELifecycle.md#pie-follow-up-after-object-construction-changes)
for the original write and read breakdown.

## Goal

Keep one virtual `Serialize` entry and one reflected value implementation.
Give a normal field one selection decision, resolve its effective value only
when needed, and construct only the metadata its archive consumes. Preserve
the [graph contract](../../../Runtime/ObjectSystem/Serialization.md#duplication-and-graph-validation)
while removing work that serves no observable purpose.

Limit changes to the shared reflected walk and in-process duplication.
Keep package formats, transaction records, authored override intent, World
selection and partition contents unchanged. Defer spatial actor exclusion
to a separate investigation. Avoid a parallel PIE serializer, global schema
cache, new archive hierarchy and permanent profiling switches.

## UE 5.8 comparison

Paths below are relative to `D:/Programs/UE_5.8/Engine/Source/Runtime/`.
Use the symbols to recheck the reference when moving to a new revision.

| UE path and decision | Consequence for Durin |
| --- | --- |
| `Engine/Private/World.cpp` sets both `EDuplicateMode::PIE` and `PPF_DuplicateForPIE`. In `CoreUObject/Private/Serialization/DuplicateDataWriter.cpp` and `DuplicateDataReader.cpp` the archives set `PPF_Duplicate` and select unversioned properties only outside PIE. `StaticDuplicateObjectEx` also forces tagged serialization when the destination class differs. | Keep mode visible to native [Actor](../../../../Engine/Source/Runtime/Engine/Private/Engine/Actor.cpp) and [Level](../../../../Engine/Source/Runtime/Engine/Private/Engine/Level.cpp) serializers. Do not infer a universal binary fast path from ordinary UE duplication. |
| `CoreUObject/Private/UObject/Obj.cpp` routes ordinary PIE script properties through `SerializeTaggedProperties`. In `Class.cpp`, `UStruct::SerializeVersionedTaggedProperties` filters through `FProperty::ShouldSerializeValue`, considers defaults and overrides when applicable, then constructs `FPropertyTag` for emitted values. `Property.cpp` distinguishes transient, duplicate-only, PIE and transaction rules. | UE has a consumer for tags. Durin replays values in traversal order. Retain its selection rules and skip unused metadata. Adding default deltas would require compatible initialization and an omission protocol on both ends. Exclude that change here. |
| `CoreUObject/Private/UObject/UObjectGlobals.cpp` uses one memory stream, a source-to-copy annotation, default subobject matching and a worklist. It writes sources before reading destinations. Object pointer operators write a source pointer and resolve the annotation on read. | Reuse storage and keep one authoritative remap. Durin gathers Outer trees up front, supports sibling roots, and bounds each immediately replayed payload. Preserve those semantics. UE's process-local pointer representation does not justify accepting arbitrary pointer bytes. |

## Deletion decisions

The main implementation is [Archive.cpp](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/Archive.cpp).
Check the public [archive interfaces](../../../../Engine/Source/Runtime/CoreDObject/Public/DObject/Archive.h)
and [field contracts](../../../Runtime/ObjectSystem/Serialization.md#object-state-and-field-selection)
before changing what native serializers can observe.

| Current work | Decision and boundary |
| --- | --- |
| `SerializeDObjectProperties` and the reflected Struct fallback repeat filtering, field entry, value resolution and fixed-array iteration. | Share the loop body. Keep object base marking, Struct omission reporting, native Struct serialization and PostDeserialize at their current owners. Preserve inherited order and error paths. |
| Element zero is resolved before field entry and again inside the loop. The Duplicate writer uses the default live value. | Remove both policy queries from ordinary duplication. Preserve omission before opening a field, replacements and partial-array rejection for [package capture](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/PackageCapture.cpp) and [transactions](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/TransactionSerialization.cpp). Check scope-dependent overrides before reusing element zero outside Duplicate. |
| `MakeFieldDescriptor` builds recursive logical types, including shared allocations for containers. The property chain copies the descriptor. | Keep declaring type, field name and container indices for diagnostics. Audit full descriptor observers including native callbacks, [default planning](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/DefaultDeltaPlan.cpp), transaction schema and [package loading](../../../../Engine/Source/Runtime/Engine/Private/Asset/AssetPackageLoadArchive.cpp). Remove eager type construction only where unused. Do not expose a fabricated partial descriptor. |
| `RegisterField` interns paths into `NodeIds` and `ActiveNodes` on each pass. | Stage 0 found an extra guarantee on both passes. Retire it for Duplicate in Stage 1. Preserve base-call and scope balance checks and useful failure paths. The test named `DuplicateWriter` in [ReflectionTypeTests](../../../../Engine/Tests/Native/CoreDObjectTests/Private/ReflectionTypeTests.cpp) uses the default ObjectGraph purpose. Keep that coverage. |
| Each source allocates a byte buffer. External hard references use a growing linear search. | Clear and reuse one invocation-local buffer after each reader finishes. External token uniqueness has no known caller. First try appending external references by occurrence and clearing the table with each payload. Measure peak storage for repeated references. |
| `Sources`, `Duplicates`, `SourceIds`, `DuplicateById` and `ExternalReferences` overlap. | Preserve ordered traversal, destination identity and bounded decoding. Remove redundant lookup tables only if the replacement is smaller and maintains invalid-token rejection. Never give weak-only external references ownership. |
| Map normalization and weak property filtering | Duplicate already skips canonical Map ordering. Leave it off. Keep the transient weak exception, including nested values that must remap. Measure the recursive type walk before considering changes. |

## Stage 0 findings

Started clean at `cf0d56862`, MSVC 19.44.35228.0, `Win64-Debug-DurinEditor`.
Only the group regression test and this plan remain in source control.
The [previous PIE comparison](WorldSceneAndPIELifecycle.md#pie-follow-up-after-object-construction-changes)
at `22f6a9be6` applies unchanged. The intervening diff contains only two
documents. Reuse its test-renderer and Vulkan controls, startup, stop,
failed startup, GC and memory results. The additional measurements here
isolate work within the first World copy.

### UE alignment and contract decisions

- **Remove exhaustive field history from the private copy archives.** In UE
  5.8, `Core/Public/Serialization/StructuredArchiveDefines.h` defaults
  `DO_STRUCTURED_ARCHIVE_UNIQUE_FIELD_NAME_CHECKS` to zero. The optional
  `FStructuredArchiveRecord::EnterField` check in
  `Core/Private/Serialization/StructuredArchiveSlots.cpp` is per container
  on non-loading archives. It is a development assertion. Durin currently
  rejects a repeated path on either pass, including repeats that consume
  no bytes. Retire that extra guarantee **only for Duplicate**. Do not
  replace it with a second validator or rely on byte counts to detect
  same-size mistakes. Preserve general ObjectGraph and schema validation.
- **Keep the current property stack.** UE `Core/Private/Serialization/Archive.cpp`
  lazily creates the chain. `ArchiveSerializedPropertyChain.h` stores
  property pointers with eight inline slots. `CoreUObject/Private/UObject/PropertyTag.cpp`
  scopes the active property, while `Class.cpp` gates additional load path
  tracking on `bTrackSerializedPropertyPath`. Model the distinction between
  the current path and the set of all paths ever visited. Durin needs native
  field names, declaring types and container indices even when no reflected
  property exists. Keep visitor invalidation and owned error paths. Avoid
  copying recursive schema into each stack slot if consumers can obtain it
  from the property when needed. No new inline container is required.
- **Filter before building metadata.** UE `Property.cpp` tests skip flags
  and archive policy. Its PIE tagged path still needs tags for emitted
  fields. Durin's positional duplicate stream has no tag reader. Preserve
  mode, virtual serialization and the existing transient weak exception.
  UE's `FArchiveUObject::SerializeWeakObjectPtr` passes a resolved object
  through the archive. Durin explicitly clears weak-only external targets.
  Treat this as a distinct graph policy, outside the field optimization.
- **Keep checked references.** UE uses its annotation for in-process source
  pointers. Durin rejects process addresses in generic memory archives.
  External identity must round-trip, but external indices need no stability
  beyond immediate replay. There is no reason to scan earlier payloads for
  a matching external. Defer wider remapping changes until reference-heavy
  workloads warrant them.

### Consumers and negative cases

The Engine, Sandbox and RoadWeaver inventory is in `Build/Dup0/callers.txt`
and `serialization.txt`. Asset tools and material editors duplicate ordinary
objects. Map travel, streaming, editor PIE and partition cells use the same
graph entry points. RoadWeaver has a direct integration test. Sandbox adds
no separate archive policy. Actor and Level observe mode. ISM loading can
roll back invalid rows and rebuild its index. Keep native callbacks.

The asset redirect archive consults the public chain. Package capture and
transaction writers implement omission or replacement. Package load,
default planning and transaction schema observe descriptors. Snapshot and
transaction archives require canonical map order. Editable copy, discovery
and partition reference collection share value traversal. Do not change
these policies to simplify the private reader and writer.

Temporary fault injection used a mixed native/reflected serializer with both
`StaticDuplicateObjectEx` and two sibling roots in `DuplicateObjectGroup`.
Both remapped the valid graph and omitted a transient scalar. Every failure
left the output map empty. Repeating a reflected name in a native field
failed on write or on read alone, reporting the parent path and the field
in the message. Omitting or repeating the base call failed. Reading an extra
integer failed at `Tail`. An extra written integer and skipping the native
load left 4 and 38 bytes respectively and failed without a field path.
Keep these last checks and distinguish incomplete consumption from a
duplicate field. The permanent group test covers a reflected/native cycle,
a weak reference inside a Struct, transient omission and PIE mode.

### Cost of the initial World copy

Five successful starts after warmup per map, Vulkan replay. The table sums
both directions per sample and reports medians. Times are exclusive ms.
Allocation columns count Debug CRT normal allocation/reallocation requests
and cumulative requested bytes in a separate process. They do not measure
retention. Chain cost covers Push and PopPropertySegment including node
unwind. Registration covers lookup and insertion, excluding table destruction.

| Work | Child calls | ms | Requests / bytes | Partition calls | ms | Requests / bytes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| MakeFieldDescriptor | 4,994 | 1.046 | 522 / 45,936 | 5,386 | 1.131 | 524 / 46,112 |
| RegisterField | 4,994 | 4.022 | 5,922 / 639,440 | 5,386 | 4.188 | 6,374 / 686,670 |
| Chain push + pop | 10,260 | 1.617 | 1,868 / 201,600 | 11,164 | 1.730 | 1,854 / 200,256 |
| Property selection including transient weak walk | 6,046 | 1.220 | 2,622 / 109,216 | 6,430 | 1.193 | 2,606 / 108,480 |
| ResolvePropertySaveValue | 9,988 | 0.425 | 0 / 0 | 10,772 | 0.459 | 0 / 0 |
| SerializePropertyValue self | 5,130 | 4.540 | 2,222 / 221,364 | 5,582 | 4.840 | 2,360 / 231,723 |
| Raw byte operations | 5,794 | 1.875 | 1,138 / 57,656 | 6,110 | 1.955 | 1,132 / 60,586 |

The child and partition copies emitted 14,338 and 15,396 bytes across
134 and 133 objects. Peak individual payload buffer capacities were 681 and
1,369 bytes with 1,127 and 1,124 growth events. Neither World copy performed
an external lookup. Timing scopes add overhead. These rows omit some work
and should not be summed into an end-to-end speedup.

### Paired check of the UE-style validation boundary

Separate processes showed substantial host-load drift. Repeat in one
process per map with two warmups, then eight ABBA blocks. A uses existing
checks. B bypasses only `RegisterField` for Duplicate, retaining the active
stack and base and scope checks. No per-field timers or CRT hooks. Each
adjacent pair contains one A and one B. Percentages below are medians of
the 16 paired reductions, not ratios of the two column medians.

| Successful embedded PIE, ms | A median [range] | B median [range] | Paired reduction |
| --- | ---: | ---: | ---: |
| Child initial World copy | 21.611 [19.161–39.715] | 16.087 [13.572–28.428] | 29.3% |
| Partition initial World copy | 21.599 [19.626–45.288] | 16.319 [12.767–28.224] | 30.3% |
| Child start | 35.252 [31.822–61.880] | 27.460 [23.554–43.010] | 27.4% |
| Partition start | 43.393 [38.855–82.386] | 35.626 [29.718–55.126] | 25.8% |

All 32 pairs favored B for the World copy. GC checkpoints returned to one
scene, original live RHI bytes, no pending retirements and zero PIE Worlds.
This diagnostic includes avoided cleanup costs and workload noise. It
estimates an opportunity in Debug, with no change shipped in Stage 0.

### Isolated controls and next steps

Each sample duplicates a root and 48 children. Median total ms from ten
uninstrumented copies per mode after warmup. Diagnostics on the right are
from separate PIE-mode runs. Scan includes table insertion and index lookup.

| Shape | Normal | PIE | Instancing | Payload / peak object buffer, bytes | External scan ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 24 scalar fields per child | 5.552 | 5.511 | 5.455 | 4,608 / 135 | 0 |
| Nested Struct, fixed array, vector and Map | 6.046 | 6.250 | 6.136 | 3,696 / 90 | 0 |
| Mixed fields, 768 references to 1 external | 12.124 | 12.720 | 12.173 | 15,552 / 474 | 0.493 |
| Same, 48 externals | 12.322 | 12.584 | 11.964 | 15,552 / 474 | 0.577 |
| Same, 768 externals | 13.707 | 13.073 | 13.068 | 15,552 / 474 | 1.040 |

1. Move the isolated removal of Duplicate path interning to the start of
   Stage 1. Document the intentional diagnostic change with the code. Keep
   the independent negative tests for generic archives. Reuse byte buffer
   capacity next, preserving new reader and writer state per object.
2. Share the reflected loop and skip redundant default policy queries.
   Inspect the transient weak walk before adding storage. It creates a
   visited set and recursive callable even for simple transient fields.
   Check the property kind before allocating traversal state.
3. Keep descriptor and stack changes in Stage 2. Scalar descriptors made
   no heap requests. Reducing container allocations and full descriptor
   copies is a better target than caching all fields.
4. Remove the cross-payload external scan with reference-heavy tests.
   It cannot explain the measured World-copy timings. Avoid a wholesale
   switch to raw pointers or a global lookup cache.

Local ignored `Build/Dup0/` holds `fixture.cpp`, `contracts.csv`,
`clean.csv`, `profile.cpp`, `temp*` sources, `*.stats`, `summary.py`,
`summary.txt`, `paired*.cpp`, `paired*.csv`, `paired.py` and logs.
Use `FCoreDObjectReflectionTests.DupProbe*` for controls and
`FLevelMapLifecycleTests.StageFourPIE` for the Vulkan fixture. Set
`DUP_RUN` to clean with original Archive, or tcore, tchild, tpart for
exclusive timing and acore, achild, apart for allocations. Use fresh stats
files. The paired fixture uses pairedchild and pairedpart as `PIE4_RUN`
and the [same partition switch](WorldSceneAndPIELifecycle.md#stage-4-verify-retirement-and-close-the-migration).
The first nested fixture had incomplete Struct operations. The reported
fixture uses full native operations for transactional load. Restored sources
passed CoreObjectTests, EditorHostToolTests and WorldTests together.

## Stage 1 results

Compared clean `4200189da` with Stage 1 on the Stage 0 preset. Duplicate now
walks fields in order without retaining path history. Single and grouped
fault injections accepted a repeated name on either pass and preserved
nested copies. Missing or double base calls, truncation and unread bytes
still failed without publishing copies. The active path identified the
truncated native field. The shared walk preserves package and transaction
overrides. Neither override depends on field entry for element zero.

### PIE comparison

Separate processes showed wide timing ranges, including a slower child
run during development. Repeated the Stage 0 ABBA check with the complete
old and new walks and duplication loops in one binary. Each row reports
16 adjacent pairs after two warmups. Percentages are median within-pair
reductions. 63 of 64 pairs improved on both start and World copy.

| Backend and map | Start | World copy |
| --- | ---: | ---: |
| Test child | 31.0% | 36.1% |
| Test partition | 25.0% | 32.8% |
| Vulkan child | 34.7% | 37.0% |
| Vulkan partition | 25.7% | 31.4% |

Separate production runs, ms median [range], ten cycles per row. Setup is
child startup or partition preparation. The paired results above control
for machine load. No consistent stop-time improvement is assumed.

| Backend, map, stage | Start | World copy | Setup | Stop | Failed start |
| --- | ---: | ---: | ---: | ---: | ---: |
| Vulkan child S0 | 29.71 [28.67-30.87] | 17.60 [17.24-19.37] | 10.46 [9.85-12.04] | 1.69 [1.48-2.33] | 30.84 [30.24-34.32] |
| Vulkan child S1 | 22.18 [21.10-25.15] | 12.94 [11.65-14.74] | 8.24 [7.25-9.42] | 1.68 [1.53-1.98] | 24.35 [22.66-26.89] |
| Vulkan partition S0 | 38.29 [35.91-41.56] | 19.26 [18.41-19.67] | 18.28 [16.36-21.14] | 0.91 [0.74-1.29] | 39.57 [37.14-43.89] |
| Vulkan partition S1 | 32.50 [29.12-35.75] | 14.41 [11.69-18.01] | 17.02 [15.80-18.42] | 1.04 [0.76-1.25] | 33.54 [28.74-42.77] |
| Test child S0 | 28.02 [27.17-29.57] | 17.57 [16.67-17.95] | 10.06 [9.10-10.78] | 1.66 [1.38-1.74] | 29.97 [28.85-31.03] |
| Test child S1 | 22.62 [21.16-28.79] | 13.45 [12.23-18.24] | 7.93 [7.26-10.66] | 1.69 [1.43-2.75] | 25.41 [20.90-36.88] |
| Test partition S0 | 38.59 [33.05-64.94] | 19.51 [18.01-32.10] | 18.36 [14.62-32.14] | 0.98 [0.71-1.53] | 40.09 [35.85-64.75] |
| Test partition S1 | 29.25 [26.30-33.93] | 13.19 [11.61-15.84] | 15.36 [13.77-17.59] | 0.88 [0.73-0.96] | 30.92 [27.45-32.42] |

Scene, object, PIE World, live RHI and pending counts returned to their
pre-start values after GC. Consecutive pre-start heap deltas still had a
median of +1,632 bytes for every case. Scratch savings do not resolve it.

### Duplicate costs

Duplicate registration and save-value queries fell to zero in both
directions. Payload sizes, descriptor counts and active path pushes stayed
unchanged. Stage 0 to Stage 1 medians below use the same Debug CRT probe.
Write and read sum exclusive tagged times in ms per pass, excluding untagged
work. These instrumented times include probe overhead. Allocation counts and
cumulative requested bytes cover the whole replay loop separately.

| PIE case | Write | Read | Requests | Requested bytes | Buffer growths | Peak byte capacity |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Child World | 9.45 → 7.87 | 8.52 → 8.02 | 23,135 → 15,954 | 1,536,436 → 839,468 | 1,127 → 13 | 681 → 757 |
| Partition World | 9.88 → 8.19 | 8.98 → 7.85 | 23,617 → 15,993 | 1,592,971 → 848,696 | 1,124 → 17 | 1,369 → 1,702 |
| Scalar | 3.64 → 1.65 | 2.71 → 1.05 | 5,865 → 2,898 | 379,424 → 95,178 | 384 → 8 | 135 → 135 |
| Nested | 3.59 → 2.17 | 3.52 → 2.19 | 7,977 → 5,249 | 540,032 → 285,939 | 336 → 7 | 90 → 90 |
| 1 external | 7.31 → 5.94 | 5.84 → 4.96 | 13,306 → 10,013 | 815,512 → 475,467 | 480 → 10 | 474 → 474 |
| 48 externals | 7.90 → 5.54 | 6.21 → 4.58 | 13,316 → 10,013 | 817,024 → 475,467 | 480 → 10 | 474 → 474 |
| 768 externals | 8.25 → 5.32 | 6.35 → 4.52 | 13,323 → 10,013 | 841,222 → 475,467 | 480 → 10 | 474 → 474 |

The reused buffer sometimes retains more capacity until return. All three
external fixtures needed 152 bytes of pointer capacity for 16 occurrences
per payload. A single repeated target previously needed just one slot.
A large single payload can still require storage proportional to occurrences.

Uninstrumented isolated medians in ms, ten samples per mode, same order as
Stage 0. The one-target PIE sample showed no speedup despite fewer requests.

| Shape | Normal | PIE | Instancing |
| --- | ---: | ---: | ---: |
| Scalar | 5.56 → 3.35 | 5.73 → 3.24 | 5.37 → 3.04 |
| Nested | 5.86 → 3.84 | 5.55 → 4.43 | 5.95 → 4.48 |
| 1 external | 11.83 → 9.60 | 11.43 → 11.52 | 11.69 → 9.65 |
| 48 externals | 12.16 → 10.25 | 11.92 → 10.67 | 11.83 → 11.12 |
| 768 externals | 11.86 → 9.20 | 11.46 → 10.20 | 12.04 → 8.62 |

Local ignored `Build/Dup1/` holds pre/end production CSVs, paired controls,
`profile2.cpp`, t2/a2 stats, `comparison.py`, `paired.py` and `metrics.py`.
The intermediate post run exposed extra visitor allocations. Capturing
one archive reference removed them without changing the visitor API.
After removing the probes, all six targets listed under
[measurement and acceptance](#measurement-and-acceptance) passed together.

## Stage 2 results

Started at `328845902`. Like UE 5.8's property stack, field entry uses the
existing reflected property. The borrowed view also accepts explicit native
descriptors. Only schema consumers request a full descriptor. The chain
keeps names and selectors so checked paths can outlive the callback without
borrowing reflection metadata. No schema cache or extra validation pass.
The [serialization](../../../Runtime/ObjectSystem/Serialization.md) and
[visitor](../../../Runtime/ObjectSystem/PropertyOverrides.md) contracts describe
the API change. Stage 1 and Stage 2 fault reports matched byte for byte.

### Cost per World copy

Same MSVC Debug preset and five successful Vulkan starts per allocation run.
Both passes combined. Byte counts are cumulative Debug CRT requests.

| Metric | Child S1 → S2 | Partition S1 → S2 |
| --- | ---: | ---: |
| Full reflected descriptors | 4,994 → 0 | 5,386 → 0 |
| Chain pushes, also pops | 5,130 unchanged | 5,582 unchanged |
| Chain bytes | 201,600 → 105,600 | 200,256 → 104,896 |
| Replay requests | 15,954 → 15,432 | 15,993 → 15,469 |
| Replay bytes | 839,468 → 697,532 | 848,696 → 707,224 |
| Tagged write / read ms | 7.87 / 8.02 → 4.45 / 3.99 | 8.19 / 7.85 → 4.72 / 4.33 |

All saved requests came from descriptor construction. Chain storage still
grows by depth. Payloads, buffer growth counts and peak capacities matched
Stage 1 for both maps and every isolated shape. Tagged times include probe
overhead and omit untagged work.

### End-to-end measurements

Production runs used the Stage 1 protocol and saved S1 samples, ten cycles
per row. Times in ms are median [range]. Setup is child startup or partition
preparation. Stop also changed, so the raw differences include host load.

| Backend, map, stage | Start | World copy | Setup | Stop | Failed start |
| --- | ---: | ---: | ---: | ---: | ---: |
| Vulkan child S1 | 22.18 [21.10-25.15] | 12.94 [11.65-14.74] | 8.24 [7.25-9.42] | 1.68 [1.53-1.98] | 24.35 [22.66-26.89] |
| Vulkan child S2 | 16.39 [16.02-17.42] | 9.68 [9.41-10.04] | 5.81 [5.54-6.27] | 1.41 [1.34-1.64] | 18.07 [17.47-18.45] |
| Vulkan partition S1 | 32.50 [29.12-35.75] | 14.41 [11.69-18.01] | 17.02 [15.80-18.42] | 1.04 [0.76-1.25] | 33.54 [28.74-42.77] |
| Vulkan partition S2 | 21.30 [21.15-21.63] | 9.73 [9.52-9.83] | 10.95 [10.83-11.40] | 0.64 [0.58-0.91] | 22.42 [22.18-23.11] |
| Test child S1 | 22.62 [21.16-28.79] | 13.45 [12.23-18.24] | 7.93 [7.26-10.66] | 1.69 [1.43-2.75] | 25.41 [20.90-36.88] |
| Test child S2 | 15.92 [15.31-17.05] | 9.86 [9.38-10.84] | 5.58 [5.41-5.80] | 1.32 [1.26-1.53] | 16.97 [16.31-23.55] |
| Test partition S1 | 29.25 [26.30-33.93] | 13.19 [11.61-15.84] | 15.36 [13.77-17.59] | 0.88 [0.73-0.96] | 30.92 [27.45-32.42] |
| Test partition S2 | 21.84 [21.47-23.75] | 10.02 [9.91-11.57] | 11.43 [11.17-12.32] | 0.71 [0.67-0.86] | 22.59 [20.54-23.84] |

After GC, Scene, object, PIE World, live RHI and pending counts matched
pre-start values. Median consecutive pre-start heap growth stayed at 1,632
bytes in all cases.

A separate ABBA control toggled only the extra work of materializing and
copying descriptors into reusable depth slots during Duplicate. Both paths
used Stage 2 storage. This isolates the operation approximately, without
reproducing the old layout. Per 16 adjacent pairs after two warmups, median
World-copy reductions were 12.7% (Vulkan child), 10.5% (Vulkan partition),
5.6% (test child) and 12.9% (test partition). The lean path won 47/64
pairs. This is a directional Debug estimate.

Isolated medians in ms, ten copies per mode. The first three columns are
Stage 2 production runs compared with the Stage 1 table above. The final
columns use separate instrumented PIE runs.

| Shape | Normal | PIE | Instancing | Write / read ms | Requests | Requested bytes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Scalar | 2.20 | 2.21 | 2.25 | 1.16 / 0.69 | 2,898 | 87,498 |
| Nested | 2.84 | 2.82 | 2.86 | 1.30 / 1.31 | 4,865 | 206,067 |
| 1 external | 6.72 | 6.73 | 6.63 | 3.65 / 2.88 | 8,957 | 359,499 |
| 48 externals | 6.71 | 6.67 | 6.66 | 3.69 / 2.80 | 8,957 | 359,499 |
| 768 externals | 6.49 | 6.65 | 6.84 | 3.70 / 2.79 | 8,957 | 359,499 |

Local ignored `Build/Dup2/` holds end and paired CSVs, fault reports,
temporary probes, stats and the comparison, metrics and paired scripts.
With probes removed, the six targets under [measurement and acceptance](#measurement-and-acceptance)
passed together with EditorAssetWorkflowTests, EditorOperationTests,
RoadSceneIntegrationTests, RoadEditorIntegrationTests and SandboxGameplayTests.
The Win64 Debug Editor all build passed.

## Stage 3 results

Compared `d127266f5` with the final Stage 3 code on the same Win64 Debug
Editor preset. Like UE 5.8's `FDuplicatedObjectAnnotation` and ordered work
list, one source lookup serves all copies. UE resolves serialized source
addresses through the annotation. Durin keeps checked one-based IDs.

- `SourceIds` deduplicates discovery, rejects repeated roots and encodes hard
  and weak references. Parent-first entries bind source, parent ID and copy.
  Construction, decoding, ledger copy, validation, reverse PostLoad and
  publication use those entries directly. Removed two sets, a source-to-copy
  map, a destination array and the second indexing pass.
- The constructed-inner claim set guards reuse of a destination object.
  Root keys allow rollback and retirement checks across callbacks. The
  per-payload external table keeps process addresses out of the stream.
  The optional caller map receives completed results only.

### Allocation and storage

The Stage 2 probe started after index construction. Added a separate Debug
CRT run covering discovery through result publication on both revisions.
Medians below count cumulative requests and bytes including constructed
objects. They do not measure retained heap. Peak live table sizes are
reported separately in their native units.

| Case | Requests S2 → S3 | Bytes S2 → S3 | Ordered vector capacity, bytes | Internal hash entries | Buckets |
| --- | ---: | ---: | ---: | ---: | ---: |
| Child World | 18,769 → 18,481 | 940,193 → 919,267 | 2,200 → 3,384 | 468 → 198 | 1,608 → 576 |
| Partition World | 18,782 → 18,496 | 948,349 → 927,487 | 2,192 → 3,384 | 465 → 197 | 1,608 → 576 |
| Scalar | 3,545 → 3,430 | 129,062 → 126,318 | 896 → 1,512 | 148 → 49 | 208 → 72 |
| Nested | 5,944 → 5,829 | 266,195 → 263,451 | 896 → 1,512 | 148 → 49 | 208 → 72 |
| Mixed, each diversity | 10,372 → 10,257 | 445,355 → 442,611 | 896 → 1,512 | 148 → 49 | 208 → 72 |

The larger contiguous entries include the parent ID. Hash counts include
constructed-inner claims and exclude caller output. These sizes at replay
entry exclude allocator overhead and transient reallocations. Replay-only
allocation counts and bytes matched Stage 2. All payload lengths, growth
counts and peak byte and external capacities matched too.

### Timing

Independent runs repeated the two-process protocol in reverse map order
on the second pass. Each row shows median [range] ms over ten samples.
Setup is child startup or partition preparation.

| Backend, map, stage | Start | World copy | Setup | Stop | Failed start |
| --- | ---: | ---: | ---: | ---: | ---: |
| Vulkan child S2 | 17.07 [16.32-18.20] | 9.95 [9.53-11.04] | 5.82 [5.72-6.94] | 1.50 [1.30-1.90] | 18.51 [17.93-19.74] |
| Vulkan child S3 | 19.86 [17.86-26.28] | 11.24 [9.73-15.79] | 7.26 [6.06-9.67] | 1.75 [1.51-4.66] | 23.04 [18.77-40.71] |
| Vulkan partition S2 | 22.34 [21.80-24.78] | 10.28 [9.68-12.13] | 11.24 [10.97-12.74] | 0.71 [0.61-0.82] | 23.23 [22.54-24.72] |
| Vulkan partition S3 | 23.52 [21.63-29.13] | 10.33 [9.72-13.24] | 11.92 [11.01-16.20] | 0.74 [0.61-1.22] | 26.04 [22.62-29.75] |
| Test child S2 | 16.32 [16.02-20.58] | 10.08 [9.50-12.53] | 5.89 [5.50-7.04] | 1.39 [1.28-2.32] | 17.87 [16.75-25.13] |
| Test child S3 | 18.54 [15.42-22.73] | 10.53 [9.48-14.26] | 6.02 [5.38-10.27] | 1.48 [1.27-3.02] | 18.41 [16.70-24.07] |
| Test partition S2 | 21.82 [21.13-24.00] | 9.71 [9.61-10.71] | 11.58 [10.93-13.97] | 0.71 [0.68-0.79] | 22.46 [21.88-23.24] |
| Test partition S3 | 23.96 [21.55-42.55] | 10.98 [9.92-24.50] | 12.10 [11.21-17.46] | 0.92 [0.75-1.11] | 25.78 [22.85-31.02] |

All four independent start medians were slower. Stop times also increased.
To reduce process and load effects, a second binary alternated the complete
Stage 2 and Stage 3 functions in ABBA order. After two warmups, 46/64 World
copies and 42/64 starts were faster. Median paired reductions below suggest
a small World-copy improvement. No reliable overall PIE speedup is claimed.

| 16 pairs each | World copy | Start |
| --- | ---: | ---: |
| Vulkan child | 1.4% | 2.6% |
| Vulkan partition | 1.6% | 1.8% |
| Test child | 3.8% | ~0% |
| Test partition | 3.8% | 2.9% |

Isolated production medians in ms, ten samples per mode. The last columns
use separate Stage 3 probes for tagged PIE write/read ms and bytes.

| Shape | Normal S2 → S3 | PIE S2 → S3 | Instancing S2 → S3 | Write / read | Payload / peak buffer |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 2.18 → 2.16 | 2.30 → 2.13 | 2.36 → 2.18 | 1.17 / 0.69 | 4,608 / 135 |
| Nested | 2.84 → 2.79 | 2.81 → 2.86 | 2.88 → 2.87 | 1.35 / 1.34 | 3,696 / 90 |
| 1 external | 6.84 → 7.08 | 6.78 → 6.72 | 6.79 → 6.52 | 3.72 / 2.86 | 15,552 / 474 |
| 48 externals | 7.19 → 6.62 | 6.60 → 6.77 | 6.93 → 7.54 | 3.68 / 2.80 | 15,552 / 474 |
| 768 externals | 6.80 → 6.94 | 7.14 → 6.83 | 7.10 → 7.16 | 3.76 / 2.94 | 15,552 / 474 |

After GC, Scene, object, PIE World, live RHI and pending counts returned
to pre-start values. Median growth between consecutive pre-start heap
checkpoints remained +1,632 bytes. This work did not resolve that drift.
Local ignored `Build/Dup3/` holds pre/end and paired CSVs, b/n whole-copy
and t/a replay stats, fault reports, temporary probes, comparison, metrics,
total, paired and abcore scripts and test logs.

## Implementation Stages

### Stage 0: Measure the field walk and establish deletion boundaries

- [x] Record the actual revision, clean state, build preset, toolchain and
  fixture paths. Inventory archive subclasses, property chain readers,
  custom serializers, save overrides and graph entry points across Engine,
  Sandbox and RoadWeaver. Classify each candidate as removable, constrained
  by a named consumer, or requiring a deliberate contract change.
- [x] Exercise actual `StaticDuplicateObjectEx` and `DuplicateObjectGroup`
  with mixed native and reflected fields. Characterize omitted and repeated
  fields, load-only repetition, missing base calls, path reporting and
  truncated or trailing payloads. Separate ObjectGraph expectations from
  Duplicate requirements. Avoid turning incidental token values or call
  counts into permanent API guarantees.
- [x] Capture the workloads below. Attribute descriptor creation, path
  registration, policy calls, reference searches, buffer growth and actual
  value serialization separately. Count allocations and bytes as well as
  time. Use isolated diagnostic runs and avoid double-counting nested calls.
- [x] Exit with a ranked removal list, a reproducible baseline and a
  decision on which Duplicate-only guarantees can be dropped. Record any
  change of contract here before implementation.

### Stage 1: Remove redundant field history and repeated work

- [x] Remove full-path registration for the private duplicate writer and reader
  as decided in Stage 0. Keep existing diagnostics for the remaining errors.
  Update the owning serialization contract and verify the new boundary with
  both native and reflected fields. Keep generic archive uniqueness checks.

- [x] Keep the byte buffer outside the source loop. Start each payload empty
  with fresh reader and writer state. Test large then small objects, nested
  duplication and errors. Retain exact per-object consumption checks.
- [x] Share object and Struct field processing. Skip save-value resolution
  where the archive always uses the live value. Keep policy at the field
  boundary, without adding purpose checks to individual value kinds.
- [x] Remove the external linear scan if the Stage 0 identity audit permits
  per-payload indices. Measure many unique and many repeated references.
  Skip this intermediate change if Stage 3 will remove the table directly.
- [x] Exit when the duplicate walks and redundant calls are gone, or the
  remaining consumer is recorded. Compare allocations and time to Stage 0.

### Stage 2: Narrow metadata and field validation to actual consumers

- [x] Use the existing reflected property as the source of field identity.
  Defer recursive type construction to full descriptor consumers if the
  measurements justify it. Keep explicitly supplied native fields working.
- [x] Keep property chain maintenance proportional to active nesting. Preserve
  native and reflected field identity, container positions and visitor lifetime.
- [x] Exit with tests for the chosen Duplicate contract, unchanged diagnostics
  for retained failures, and unchanged schema and path behavior for other
  archives. Document any intentionally retired guarantee in the owning
  [serialization contract](../../../Runtime/ObjectSystem/Serialization.md).

### Stage 3: Simplify reference remapping and close the comparison

- [x] Trace each retained map to graph construction, hard or weak reference
  remapping, validation or result publication. Consolidate redundant indices
  only if the change reduces total work. Keep the checked token scheme if
  a simpler representation loses bounds or lifetime safety.
- [x] Verify default subobject reuse, sibling cycles, shared external hard
  references, cleared external weak references, native reference fields,
  authored overrides, validation before PostLoad, optional PostLoad suppression,
  callback retirement, rollback and publication of successful copies only.
- [x] Repeat the full comparison. Report timing distributions, allocations,
  peak temporary storage and post-GC growth. Remove temporary probes and
  adapters. Reject complexity with no demonstrated benefit. Close only after
  recording final revision, tests, evidence paths and remaining limitations.

## Measurement and acceptance

Follow the [build](../../../Agents/BuildAndRun.md) and [testing](../../../Agents/Testing.md)
workflows. Keep samples and diagnostic sources under ignored `Build/`.

1. Isolate same-class normal, PIE and instancing copies with scalar-heavy
   objects, nested Structs, fixed arrays, Maps and mixed references. Hold
   object counts fixed while increasing external reference diversity. Report
   write and read time, emitted bytes, allocations and peak scratch capacity.
2. Repeat the [Stage 4 embedded workloads](WorldSceneAndPIELifecycle.md#stage-4-verify-retirement-and-close-the-migration)
   on MSVC Win64 Debug Editor with the test renderer and Vulkan replay. Use
   one warmup and five measured cycles per process, two processes per map
   and backend with reversed map order. Compare same-machine revisions.
   Report median and range for start, stop and failed start, plus World copy,
   child startup and partition preparation separately. Keep diagnostic runs
   out of timing samples. Check scene counts, live Worlds, RHI recovery and
   heap deltas between consecutive pre-start checkpoints.
3. Use `CoreObjectTests` for duplication and archive failures.
   For shared field changes include `CoreTransactionContractTests`,
   `CorePropertyValueSnapshotTests` and `AssetPackageTests`. Exercise
   `WorldTests` and `EditorHostToolTests` for integration. Resolve additional
   consumers from the current registry when shared headers or policies change.
   Preserve valid results across stages. No throughput claim from a single
   noisy timing run.

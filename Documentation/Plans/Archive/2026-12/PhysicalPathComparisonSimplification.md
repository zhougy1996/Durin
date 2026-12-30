# Physical Path Comparison Simplification Plan

Summary: Centralize physical path comparison in Core and align mount classification, companion ownership and package output checks.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stages 0 through 5 are complete.

## Goal

Make equal physical paths compare and hash consistently for the same prepared
inputs. Use one component comparison for mount membership and relative output.
Keep filesystem resolution at the boundaries that require it.

| Boundary | Stage 0 divergence | Selected change |
| --- | --- | --- |
| Core | [Mounts](../../../../Engine/Source/Runtime/Core/Private/Misc/Paths.cpp) fold ASCII and later call `lexically_relative`. [Lexical paths](../../../../Engine/Source/Runtime/Core/Private/Misc/LexicalPath.cpp) compare wide characters on Windows. | Share the platform rule and produce the suffix during the successful component match. |
| Ownership | [Registry](../../../../Engine/Source/Runtime/AssetRegistry/Private/AssetRegistryState.cpp) folds Windows keys. [Deletion](../../../../Engine/Source/Editor/AssetTools/Private/AssetTools/AssetDeletion.cpp) compares raw selected paths before excluding their owners. | Use the same key for exact index operations and selected companion uniqueness. |
| Publication | [PackageWriter](../../../../Engine/Source/Runtime/Core/Private/Misc/PackageWriter.cpp) deduplicates lexical destinations differently from resolved lock keys. | Reject duplicate lexical outputs at staging and converging resolved outputs before publishing. |

In local UE 5.8.2 (CL 56702186), Core `FPaths::IsSamePath` applies
platform case rules. `FPathViews::TryMakeChildPathRelativeTo` combines
membership and suffix extraction. AssetDataGatherer consumes those view
operations. Keep Durin's case-sensitive comparison on non-Windows hosts
even though UE's `FPathViews::Equals` ignores case.

## Comparison boundaries

- Add one small `FPaths::MakePathComparisonKey` operation for normalized
  absolute physical paths. Share its case rule with component comparison.
  Keep comparisons free of filesystem queries. Preserve original spelling
  for I/O, diagnostics, relative output and case-only renames.
- Callers prepare paths once at their boundary. Use absolute lexical paths
  for exact file queries. Resolve existing prefixes for mount containment
  and writer admission before applying the comparison rule. Collapsing
  parent segments before resolving a link can change the destination.
- Keep file equality, inclusive root membership and strict descent distinct.
  Preserve rejection of invalid inputs. Keep package extension derivation in
  `PackageFiles` and logical identity in [Paths and Mounts](../../../Runtime/Assets/Packages/AssetPackages.md#paths-and-mounts).
  Leave virtual names, serialized paths, cache formats and global snapshots
  unchanged. Introduce no path wrapper, global cache or new lock service.

## Stage 0 evidence

Temporary probes on `0916e7263`, Win64-Debug-DurinEditor. CoreFileSystemTests
and EditorOperationTests passed with instrumentation. Samples and launcher
logs are under `Build/RegistryBaseline/path0*`. Engine and Sandbox source
and test searches found direct consumers in Engine only. Core lexical
helpers serve registry, project cook paths, import, cook, content browser,
thumbnails and deletion. AssetRegistry and AssetTools derive absolute
lexical keys from authored paths. Mount lookup resolves the existing prefix
and appends missing components. Writer admission makes inputs absolute and
resolves links with error codes. Keep spelling checks on publication and
case-only renames. Do not fold stored paths.

| Probe | Observed behavior and required result |
| --- | --- |
| Mounts | Root mapped to `/Game/`, mixed-case root with missing leaf preserved `MiXeD`, and dot and repeated separators normalized. A trailing separator survived classification. Sibling prefixes and escaping parents failed. Preserve containment and suffix spelling. |
| Lexical case | Slash variants matched. The default CRT comparison separated Ä and ä. Use Windows invariant non-linguistic uppercase for both keys and components, independent of mutable C locale. Keep native case elsewhere. |
| Selection | Two selected names pointed at case variants of one main file. Raw bulk uniqueness counted two, but the second package identity was absent from the header and preparation failed. Excluding the valid owner still returned one outside candidate. Require direct duplicate rejection even without the header failure. |
| Transaction | Case-variant writes collided on stage creation. A dot alias failed staging. A write and removal in either order passed staging, shared one lock key and hit a backup collision at commit. The original three-byte size survived rollback. Reject these before replacement. |

Directory symlink creation lacked privilege. A temporary junction probe
initially failed because sandboxed fixture creation was denied. After creating
the junction inside the test tree, the same probe passed for a missing leaf
outside the resolved root (`path0d.log`). Non-Windows behavior was not run.

## Stage 1 evidence

On `95e21a08c` plus the Stage 1 changes, all 13 targets passed on
`Win64-Debug-DurinEditor` without instrumentation. The selection covered
CoreFileSystemTests, PackagePersistenceTests, AssetMetadataQueryTests,
PackageRegistryContractTests, AssetPackageTests, AssetImportDataTests,
AssetCookTests, ContentBrowserDataTests, ContentBrowserWorkflowTests,
EditorOperationTests, EditorAssetWorkflowTests, ThumbnailTests and
SandboxGameplayTests. See `Build/RegistryBaseline/path1.log` and
`Build/.agent-state/logs/20261230-051203-381360-66020-ctest.log`.

The new lexical test checks hashed lookup, Windows non-ASCII case pairs,
separator variants, distinct extensions, preserved suffixes and relative
input rejection without creating the queried files. The temporary junction
probe also passed after the change (`Build/RegistryBaseline/path1junction.log`).
The Stage 0 platform limitations still apply. Mounts, Registry, deletion and
writer migration remain in Stages 2 through 4.

## Stage 2 evidence

On 1f46a3cb9d plus Stage 2, Win64-Debug-DurinEditor passed
CoreFileSystemTests (Build/path2.log). Mount classification retains the
winning suffix including a trailing separator. Three symlink cases skipped
on Windows. A temporary junction test covered missing-leaf escape in both
directions and overlapping roots (Build/path2junction.log). Non-Windows
hosts were not run.

## Stage 3 evidence

On b49bb0713 plus Stage 3, Win64-Debug-DurinEditor passed
AssetMetadataQueryTests, PackageRegistryContractTests, EditorOperationTests
and ContentBrowserDataTests (Build/path3b.log). Two deletion symlink cases
skipped. A prepared partial selection and an inspected whole package sharing
a companion failed before release. Publication, case changes, moves, removals
and outside aliases passed. Review confirmed the no-bulk early return and
indexed lookup with unchanged header and hash sites. Stage 5 measures counts.

## Stage 4 evidence

On a865194cd plus Stage 4, Win64-Debug-DurinEditor passed
CoreFileSystemTests, PackagePersistenceTests and AssetPackageTests
(Build/path4.log). Three Core symlink cases and the new writer symlink
case skipped. The same writer assertions passed with a temporary Windows
junction (Build/path4junction.log). A missing file and its alias shared
one read key. Commit rejected the batch before publishing its independent
member, released admission and left no stages after destruction.

## Stage 5 evidence

On 1653f1730 plus Stage 5, Windows Win64-Debug-DurinEditor passed the
same 13 targets listed in Stage 1 with all probes removed (Build/path5final.log).
The Content Browser directory index now compares components of a single
Core key per path. Original spellings still drive display and case-only
changes. Writer admission, post-callback ownership and final byte checks
remain independent. Engine and Sandbox searches found no direct Sandbox
calls to the shared key or lexical relative operation.

Temporary EditorOperationTests counters on 1653f1730 reproduced the
[deletion baseline](AssetDeletionContractSimplification.md#stage-6-evidence)
with real selected packages and unrelated synthetic records at 1k, 10k
and 100k registered packages. Each selection ran one scan and one accepted
deletion per size. All 15 runs matched every baseline phase for index visits,
header inspections and hash passes. Outside candidate copies were zero.
Analysis visited 0 entries for plain whole deletion, 1 for whole with bulk,
1 or 4 for partials and 5 for mixed. Plain deletion issued no ownership
query. Raw events and receipt are in Build/pathMetrics/events.txt and
Build/path5counts.log.

Final CTest receipt: Build/.agent-state/logs/20261230-113250-579784-11564-ctest.log.
1,065 cases passed. Windows symlink privileges were unavailable for seven
cases (three Core, one persistence, one cook and two deletion). The Stage 2
and 4 junction probes cover mount escape and writer aliasing on this host.
Non-Windows hosts were not tested.

## Implementation Stages

Stages run in order. Each depends on the preceding exit checks.

### Stage 0: Characterize comparison and admission boundaries

- [x] Trace callers in Engine and Sandbox from [the workspace](../../../../Durin.dworkspace).
  Separate physical equality from exact spelling checks. Identify where
  relative or missing paths become absolute and how errors propagate.
- [x] Exercise case variants, non-ASCII names, separators, dot segments,
  trailing directory separators, sibling prefixes and root equality. Record
  the Windows case mapping chosen for keys and components, including locale
  stability during index and lock lifetimes. Keep non-Windows case distinctions.
- [x] Probe mount classification, two selected bulk aliases, an excluded
  owner plus an outside alias, and duplicate writer outputs. Include a
  write/removal pair so staged file creation cannot mask a conflict. Record
  any earlier rejection and distinguish helper divergence from reachable effects.
- [x] Exit with expected outcomes and baseline results for each affected
  boundary. Identify platform or link fixtures unavailable on the test host.

### Stage 1: Share the Core comparison rule

- [x] Implement the key in [FPaths](../../../../Engine/Source/Runtime/Core/Public/Misc/Paths.h)
  and its lexical implementation. Share the platform primitive without
  allocating full path keys for every component. Keep the existing
  `TryMakeLexicalRelativePath` and `IsLexicalDescendantPath` interfaces.
- [x] Exit when [lexical tests](../../../../Engine/Tests/Native/CoreTests/Private/LexicalPathTests.cpp)
  show equal normalized file inputs work interchangeably in hashed lookups,
  unequal inputs stay distinct, suffix spelling survives and missing files
  need no disk lookup. Preserve rejection of relative and parent traversal
  inputs at the lexical containment boundary.

### Stage 2: Remove duplicate mount comparisons

- [x] Replace physical `SamePathComponent` and `IsPathWithin` with the
  shared component walk. Retain the suffix for the winning mount and remove
  the second `lexically_relative` pass. Keep virtual-root folding separate.
- [x] Preserve canonical containment, missing suffix handling, overlap
  rejection, longest matching root and existing error reporting.
- [x] Exit when [mount tests](../../../../Engine/Tests/Native/CoreTests/Private/PathsTests.cpp)
  cover mixed-case input, the mount root itself, adjacent directory names,
  a missing leaf and link escape. A successful classification must produce
  the expected relative path without parent traversal.

### Stage 3: Align companion indexing and deletion

- [x] Remove Registry's local `CompanionKey`. Use the Core key for full
  publication, delta insertion and removal, and exact lookup. Preserve all
  aliases including cached zero-extent packages. Keep folder queries separate.
- [x] Check selected companions with the same key before excluding selected
  owners. Pass original paths to inspection, hashing and deletion. Reuse
  `PackageFiles::Bulk` for identical extension derivations.
- [x] Exit when shared selected files are rejected before release, outside
  aliases still block unsafe operations, and moves, case-only updates and
  removals leave no stale bindings. Verify no ownership query without bulk,
  no full walk for exact files and no new header or hash passes.

### Stage 4: Reject duplicate package outputs

- [x] Check nonempty, distinct absolute lexical destinations at staging.
  Preserve filesystem errors and cleanup of owned stages. Keep staging
  optimistic and preserve the original destination spelling.
- [x] Replace the writer's local case conversion after weak canonicalization.
  At commit compare the acquired token's existing `GetPathCount()` with
  the output count before any replacement. Reject collisions without
  resolving paths twice or changing shared read deduplication.
- [x] Exit when lexical duplicates and resolved aliases cannot publish any
  member, destinations remain unchanged and reservations are released.
  Cover missing destinations, hard links, aliasing parents, competing readers,
  rollback and valid main/bulk writes under [physical file admission](../../../Runtime/ObjectSystem/PackagePersistence.md#physical-file-admission).

### Stage 5: Verify consumers and retire redundant work

- [x] Review remaining conversions and raw comparisons. Remove repeated work
  only for identical inputs within one phase. Preserve fresh resolution at
  commit, callback revalidation and final byte checks.
- [x] Compare the deletion baseline at 1k, 10k and 100k packages for plain,
  bulk, partial and mixed selections. Verify visits scale with requested
  files and matched aliases. Record candidate copies, header inspections
  and hash passes. Explain any change before closing the stage.
- [x] Update [Core file I/O](../../../Runtime/Core/FileIO.md#physical-path-contract),
  mount, writer and [asset mutation](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md)
  contracts where behavior changed. Exit with the final evidence below and
  all applicable [documentation checks](../../../Agents/Documentation.md#validate-changes) passing.

## Verification and handoff

Follow the [build](../../../Agents/BuildAndRun.md) and [test selection](../../../Agents/Testing.md#choose-execution)
workflows. Start with CoreFileSystemTests for lexical, mount and file transaction
behavior. Cover writer admission with PackagePersistenceTests and AssetPackageTests.
Use AssetMetadataQueryTests, PackageRegistryContractTests, EditorOperationTests
and ContentBrowserDataTests for publication, deletion and folder queries.
Trace shared API consumers across both workspace projects and cover affected
cook, editor and Sandbox targets. Expand coverage when the dependency graph
requires it. Reuse passing results for unchanged inputs.

Record revision, preset, host, selected targets, outcomes and outstanding
platform coverage here. Keep raw samples under `Build/`. Report skipped link
fixtures and untested platforms explicitly. Retain tests for observable
behavior and remove temporary instrumentation.

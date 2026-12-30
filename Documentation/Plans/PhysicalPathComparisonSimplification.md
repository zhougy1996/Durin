# Physical Path Comparison Simplification Plan

Summary: Centralize physical path comparison in Core and align mount classification, companion ownership and package output checks.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stages 0 and 1 are complete. Stage 2 is next. On Windows a mixed write and
removal reached commit with one lock key for two outputs. The tested
deletion alias was rejected by header validation. The [deletion plan](Archive/2026-12/AssetDeletionContractSimplification.md#stage-6-evidence)
supplies the exact ownership query baseline.

## Goal

Make equal physical paths compare and hash consistently for the same prepared
inputs. Use one component comparison for mount membership and relative output.
Keep filesystem resolution at the boundaries that require it.

| Boundary | Current divergence | Selected change |
| --- | --- | --- |
| Core | [Mounts](../../Engine/Source/Runtime/Core/Private/Misc/Paths.cpp) fold ASCII and later call `lexically_relative`. [Lexical paths](../../Engine/Source/Runtime/Core/Private/Misc/LexicalPath.cpp) compare wide characters on Windows. | Share the platform rule and produce the suffix during the successful component match. |
| Ownership | [Registry](../../Engine/Source/Runtime/AssetRegistry/Private/AssetRegistryState.cpp) folds Windows keys. [Deletion](../../Engine/Source/Editor/AssetTools/Private/AssetTools/AssetDeletion.cpp) compares raw selected paths before excluding their owners. | Use the same key for exact index operations and selected companion uniqueness. |
| Publication | [PackageWriter](../../Engine/Source/Runtime/Core/Private/Misc/PackageWriter.cpp) deduplicates lexical destinations differently from resolved lock keys. | Reject duplicate lexical outputs at staging and converging resolved outputs before publishing. |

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
  `PackageFiles` and logical identity in [Paths and Mounts](../Runtime/Assets/Packages/AssetPackages.md#paths-and-mounts).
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

## Implementation Stages

Stages run in order. Each depends on the preceding exit checks.

### Stage 0: Characterize comparison and admission boundaries

- [x] Trace callers in Engine and Sandbox from [the workspace](../../Durin.dworkspace).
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

- [x] Implement the key in [FPaths](../../Engine/Source/Runtime/Core/Public/Misc/Paths.h)
  and its lexical implementation. Share the platform primitive without
  allocating full path keys for every component. Keep the existing
  `TryMakeLexicalRelativePath` and `IsLexicalDescendantPath` interfaces.
- [x] Exit when [lexical tests](../../Engine/Tests/Native/CoreTests/Private/LexicalPathTests.cpp)
  show equal normalized file inputs work interchangeably in hashed lookups,
  unequal inputs stay distinct, suffix spelling survives and missing files
  need no disk lookup. Preserve rejection of relative and parent traversal
  inputs at the lexical containment boundary.

### Stage 2: Remove duplicate mount comparisons

- [ ] Replace physical `SamePathComponent` and `IsPathWithin` with the
  shared component walk. Retain the suffix for the winning mount and remove
  the second `lexically_relative` pass. Keep virtual-root folding separate.
- [ ] Preserve canonical containment, missing suffix handling, overlap
  rejection, longest matching root and existing error reporting.
- [ ] Exit when [mount tests](../../Engine/Tests/Native/CoreTests/Private/PathsTests.cpp)
  cover mixed-case input, the mount root itself, adjacent directory names,
  a missing leaf and link escape. A successful classification must produce
  the expected relative path without parent traversal.

### Stage 3: Align companion indexing and deletion

- [ ] Remove Registry's local `CompanionKey`. Use the Core key for full
  publication, delta insertion and removal, and exact lookup. Preserve all
  aliases including cached zero-extent packages. Keep folder queries separate.
- [ ] Check selected companions with the same key before excluding selected
  owners. Pass original paths to inspection, hashing and deletion. Reuse
  `PackageFiles::Bulk` for identical extension derivations.
- [ ] Exit when shared selected files are rejected before release, outside
  aliases still block unsafe operations, and moves, case-only updates and
  removals leave no stale bindings. Verify no ownership query without bulk,
  no full walk for exact files and no new header or hash passes.

### Stage 4: Reject duplicate package outputs

- [ ] Check nonempty, distinct absolute lexical destinations at staging.
  Preserve filesystem errors and cleanup of owned stages. Keep staging
  optimistic and preserve the original destination spelling.
- [ ] Replace the writer's local case conversion after weak canonicalization.
  At commit compare the acquired token's existing `GetPathCount()` with
  the output count before any replacement. Reject collisions without
  resolving paths twice or changing shared read deduplication.
- [ ] Exit when lexical duplicates and resolved aliases cannot publish any
  member, destinations remain unchanged and reservations are released.
  Cover missing destinations, hard links, aliasing parents, competing readers,
  rollback and valid main/bulk writes under [physical file admission](../Runtime/ObjectSystem/PackagePersistence.md#physical-file-admission).

### Stage 5: Verify consumers and retire redundant work

- [ ] Review remaining conversions and raw comparisons. Remove repeated work
  only for identical inputs within one phase. Preserve fresh resolution at
  commit, callback revalidation and final byte checks.
- [ ] Compare the deletion baseline at 1k, 10k and 100k packages for plain,
  bulk, partial and mixed selections. Verify visits scale with requested
  files and matched aliases. Record candidate copies, header inspections
  and hash passes. Explain any change before closing the stage.
- [ ] Update [Core file I/O](../Runtime/Core/FileIO.md#physical-path-contract),
  mount, writer and [asset mutation](../Runtime/Assets/Packages/AssetCatalogAndMutation.md)
  contracts where behavior changed. Exit with the final evidence below and
  all applicable [documentation checks](../Agents/Documentation.md#validate-changes) passing.

## Verification and handoff

Follow the [build](../Agents/BuildAndRun.md) and [test selection](../Agents/Testing.md#choose-execution)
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

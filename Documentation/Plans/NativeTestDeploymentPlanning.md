# Native Test Dependency Analysis and Deployment Planning in DBT Plan

Summary: Batch native test runtime dependency analysis and deployment planning in DurinBuildTool while preserving CMake declarations, incremental builds and DevTool test execution.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Stage 4 retained grouping after Windows Editor and Game parity checks and
three paired performance runs. The ordinary suite reproduced four known
failing targets. Keep the plan active pending macOS dylib loading and
discovery verification and disposition of the Windows failures.

## Goal

Compute shared runtime subgraphs once per equivalent configuration and scope.
Keep existing test declarations, presets, commands, registry schema, selection,
discovery, output layout and incremental deployment behavior. No new setup step,
user switch, persistent graph cache or per-test Python process.

## Ownership and ordering

- CMake owns target creation, active configuration, alias and generator
  expression resolution, directory visibility and target file paths. Capture
  direct links, target type, imported status, published runtime files, test
  roots, runtime-only roots and destination identity in the declaring scope.
  Preserve the dependency view at the end of each declaration. Share records
  only where that view is equivalent.
- Extend the existing [registry handoff](../../CMake/Testing/NativeTestRegistry.cmake)
  with a private, versioned graph input and a separate deployment plan. Use one
  configure-time DBT invocation for the workspace. Keep standalone registry
  callers working. DBT owns graph traversal, runtime selection, collision checks
  and deterministic grouping. Keep graph algorithms independent of test policy.
- Keep [CTest registration](../../CMake/Testing/NativeTestRegistration.cmake)
  and GoogleTest discovery declarations in their original directories. Apply
  the batched plan before CMake generation. Ensure deployment completes before
  either post-build or pre-test discovery runs. CMake creates the copy rules
  and dependency edges. Ninja retains incremental scheduling.
- DevTool continues to consume the existing registry. Keep Game receipts,
  plugin inventories, export components, module boundary checks, test data
  copying and sandbox policy outside this migration.

## Implementation Stages

### Stage 0: Establish the compatibility baseline

- [x] Trace [test declaration](../../CMake/Testing/NativeTestDeclaration.cmake),
  [deployment](../../CMake/Testing/NativeTestDeployment.cmake) and the
  [DBT registry](../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/native_test_registry.py)
  through the workspace and standalone CMake fixtures.
- [x] Capture a comparison manifest per test with normalized linked and
  runtime-only closures, source-to-destination pairs, writer identity,
  dependencies, discovery mode, host, labels, locks and scheduling properties.
  Save the registry, compile commands and Ninja graph alongside it.
- [x] Resolve how to share module records without traversing every closure
  in CMake. Probe late links, optional targets, sibling-local imports and
  aliases, cycles and multi-project registration. Record the stable capture
  boundaries and how changed views receive distinct identities before Stage 1.
- [x] Establish comparable fresh and warm baselines for Configure, Generate,
  graph size, a small test, a dependency-heavy test and a no-op rebuild.
  Record toolchain, preset, load, repetitions and variance. Use uninstrumented
  timings for comparisons and separate traces for attribution.

#### Capture boundary selected for Stage 1

1. Capture inside `durin_add_native_test` at the current deployment call,
   after links, host, locks and execution policy are known. Keep ordinary
   build dependencies separate from link and runtime-only edges. Preserve
   registration and discovery in the original directory. A skipped target
   contributes exclusions only.
2. Use a per-project, per-binary-directory and active-configuration view.
   Record each test's direct edges and normalized runtime-only roots. Expand
   previously unseen module nodes once in that scope. Maintain a flat list of
   observed nodes so subsequent declarations can check direct inputs without
   recomputing each root's transitive closure. Track both link properties,
   type, import identity, runtime file metadata and the base for relative
   paths. Re-resolve expressions and unresolved names in scope even if their
   text is unchanged. Reuse concrete links only under the existing resolver's
   guarantees.
3. Give each changed view a new revision. Emit changed node records against
   that revision, including newly visible edges. Bind each root to its original
   revision. DBT must resolve **all** descendants against the selected view,
   including when an unchanged parent points to a changed child. Keep earlier
   records immutable. Retain errors for evaluation only in reachable views so
   an unrelated stale node cannot fail a later declaration. Measure the cost
   of checking the flat list against the Stage 0 baseline.
4. Use the existing registry finalization after workspace registration for
   batch analysis. Engine contributes the single source inventory. Sandbox
   contributes a target to the same registry and shares the test Bin. Do not
   emit a second inventory per project. The standalone metadata fixture stubs
   target creation and discovery and calls registry generation directly.
   The runtime closure fixture calls lower-level helpers without a registry.
   Preserve both entry paths in parity testing.

The two-project probe used the same source directory with distinct binary
directories, same-named local imports and aliases, and a common cycle. Each
project resolved its own file. Only the second saw a late link and a newly
available optional target. Re-reading the first root from the parent lost
its local import and gained both late edges. This rules out a single
workspace-end lookup or a cache keyed by canonical target name alone.

#### Stage 0 evidence

Local artifacts are under `Build/nt0/`, with a snapshot in
`Build/nt0-f1ae12d97.zip`. Preserve the snapshot before reusing the directory.
The expanded trace and `manifest.py` reconstruct `manifest.json` from the
pre-migration calls and generated files. Compare future plans to this frozen
manifest independently of the trace format.

- All 172 declarations (171 Engine, one Sandbox) matched Ninja writer edges,
  registry locks and generated CTest policy. The comparison independently
  walked the captured direct links for linked and extended closures. It found
  30 tests with runtime-only roots, 3,099 writer references, 73 sets and
  53 distinct destinations. Across 4,561 non-root visits, 62 canonical names
  had one observed direct-edge list each. These are observations, not gates
  on future target counts.
- All hosts were direct. The 136 ordinary, 32 qualification and four
  characterization targets yielded 140 post-build discovery registrations
  and 168 whole-target registrations. The separate traced configuration
  passed `Durin.NativeTestDiscoveryPolicy` and `Durin.NativeTestRuntimeClosure`.
- Win64-Debug-DurinEditor, MSVC 19.44.35228.0, CMake 3.31.6, Ninja 1.12.1,
  i7-14700KF, 16 jobs. Three alternating fresh-cache and warm pairs used
  the same isolated binary path. The fresh and warm Ninja graphs had 4,748
  rules and 12,858,702 and 12,830,652 bytes respectively. Only the CMake
  regeneration and matching phony input lines differed. Rules file, compile
  commands and registry hashes matched across all six runs.

| Uninstrumented stage in seconds | Median | Range | Sample standard deviation |
| --- | ---: | ---: | ---: |
| Fresh Configure | 11.4 | 9.5–17.8 | 4.35 |
| Fresh Generate | 10.5 | 10.2–14.6 | 2.46 |
| Warm Configure | 6.3 | 6.2–8.3 | 1.18 |
| Warm Generate | 8.6 | 7.9–21.9 | 7.89 |
| GameplayTagsTests incremental / no-op | 2.03 / 1.09 | 1.97–2.07 / 1.01–1.19 | 0.05 / 0.09 |
| TextureTests incremental / no-op | 2.75 / 1.40 | 2.73–2.90 / 1.33–1.43 | 0.09 / 0.05 |

Each target had three DevTool Build stage pairs in the default tree with
dependencies deployed (three and 27 writers respectively). Back up only
that target's `NativeTestMain.cpp.obj`, rebuild and immediately repeat.
Each incremental run compiled one object and relinked. All six repeats
reported no work. These samples exclude test execution and cold deployment.
CPU readings before and after configuration ranged from 23% to 98%
(`runs.csv`). Repeat matched controls under comparable load before claiming
a speedup. The trace and extra fresh graph comparison are excluded.

### Stage 1: Export scoped direct edges and build the DBT graph

Requires the Stage 0 capture and comparison contract.

- [x] Reuse [CMake link resolution](../../CMake/Project/TargetDependencyClosure.cmake)
  and DBT record handling. Define deterministic node identities, escaping,
  source locations and format validation. Reject dangling edges and conflicting
  records with actionable context. Track all new DBT configure inputs through
  [DurinBuildTool.cmake](../../CMake/DurinBuildTool.cmake).
- [x] Implement cycle-safe shared traversal in DBT. Test diamonds, cycles,
  disconnected roots, repeated edges, equal names in different scopes,
  empty graphs and shuffled records. Never cache a partially visited cycle.
- [x] In validation fixtures compare every DBT linked closure with the CMake
  baseline. Keep production deployment unchanged until parity is demonstrated.

#### Stage 1 evidence and handoff

The validation configuration loads [NativeTestGraph.cmake](../../CMake/Testing/NativeTestGraph.cmake)
through `CMAKE_PROJECT_Durin_INCLUDE`. During coexistence the existing CMake
deployment walk supplies the flat set of reachable nodes to sample. This
avoids a second walk and avoids resolving stale, unreachable expressions.
Only direct links and runtime-only roots cross the boundary. Before removing
that walk in Stage 3, implement independent observation using the Stage 0
capture boundaries and repeat parity checks without the CMake observation set.
There is no production speedup claim at this stage.

- The private `native-test-graph` v1 TSV groups deltas by project, relative
  binary directory, active configuration and numeric declaration revision.
  Nodes carry a canonical name, source directory, type, import flag, runtime
  paths and direct edges. Roots carry the declaration file, symbolic Bin path
  and normalized runtime-only names. Fields reject tabs and line breaks.
  Lists use semicolons with literal path separators escaped as `\;`.
  [DBT](../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/native_test_graph.py)
  replays revisions in order and invalidates cached closures on replacement.
- The Stage 1 working tree based on `626623cfc` passed all 56 DBT pytest cases
  with CMake and Ninja on PATH, including the [scope fixture](../../CMake/Tests/Fixtures/NativeTestGraph/CMakeLists.txt).
  Both `Durin.NativeTestDiscoveryPolicy` and `Durin.NativeTestRuntimeClosure`
  passed in the ordinary configuration.
- Using the Stage 0 Windows toolchain and preset, `Build/nt1/verify.py`
  compared all 172 linked closures (4,635 memberships), 4,733 direct edge
  lists including runtime-only subgraphs, and the runtime-only roots against
  `Build/nt0/manifest.json`. All matched. The exporter emitted 507 node records
  and 172 roots. The registry, compile commands and Ninja rules were identical
  between control and capture in the same binary directory. Only the two
  regeneration input lines in `build.ninja` gained the three graph files.
  Raw inputs, comparison output and configure logs are in `Build/nt1/`.

### Stage 2: Prove runtime deployment parity

Requires matching linked closures from Stage 1.

- [x] Validate runtime-only roots against the original linked closure before
  extending it. Traverse static, object and interface targets without copying
  their binaries. Select non-imported shared and module binaries and collect
  published runtime files, including those from imported targets.
- [x] Produce sorted per-test deployment sets and shared writer records.
  Preserve destination scope, Windows case handling, path normalization,
  same-source reuse and rejection of conflicting sources. Keep symbolic binary
  references until CMake resolves the platform-specific filenames.
- [x] Compare every source, destination and consumer with Stage 0. Extend the
  [runtime closure probes](../../CMake/Tests/NativeTestRuntimeClosureTests.cmake)
  and DBT tests for missing targets, redundant runtime-only roots, unsupported
  expressions, collisions and invalid inputs. Verify failure during configure
  without publishing a partial plan or replacing a valid registry on DBT errors.

#### Stage 2 evidence and handoff

- The working tree based on `971d069ef` passed 63 DBT pytest cases,
  `Durin.NativeTestDiscoveryPolicy`, `Durin.NativeTestRuntimeClosure` and
  the ordinary DevTool `GameplayTagsTests` selection on Win64 Debug editor
  with the Stage 0 toolchain. Comparison did not execute all 172 tests.
- Stage 2 loaded `NativeTestDeploymentParity.cmake` through
  `CMAKE_PROJECT_Durin_INCLUDE` in an isolated configuration. The
  [planner](../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/native_test_deployment.py)
  emitted `DurinNativeTestDeployment.json` v1. Each test listed its runtime-only
  closure and sorted writer IDs. Writers retain a symbolic Bin and either a
  target name or normalized file path. The fixture resolves filenames into
  `DurinNativeTestCopies.tsv` at generation without creating copy rules.
- `Build/nt2/verify.py` matched all 172 linked, runtime-only and combined
  closures, binary and file selections, 53 writer identities (45 targets,
  eight files), and all 3,099 consumer/source/destination triples against
  `Build/nt0/manifest.json`. The Stage 1 replay also matched after normalizing
  the build root for the two generated Python archives. Control and capture
  produced identical registry, compile commands and Ninja rules. Only
  regeneration inputs differed in the Ninja build graph.
- Four configure probes exercised DBT failures for a missing runtime node,
  a linked alias declared runtime-only, an unsupported file expression and
  conflicting sources. `Build/nt2/failure.py` also injected a case-equivalent
  Assimp destination into a copy of the workspace graph. The previous valid
  registry, deployment plan and linked report remained byte-identical.
- Stage 3 must replace the temporary observation set described in Stage 1,
  apply the validated writers and retire the duplicated CMake selection and
  collision logic. Keep the target filename resolution with CMake.

### Stage 3: Apply the plan through the existing build workflow

Requires Stage 2 parity and negative coverage.

- [x] Wire the batch into workspace finalization and standalone fixtures.
  Validate plan references before applying rules. Preserve source ownership
  checks, registry identity, regeneration triggers and disabled-testing builds.
  Remove superseded test-only CMake traversal and collision policy in the same
  cutover. Keep shared helpers used by other consumers.
- [x] Retain one writer per shared destination and the existing target-specific
  Data and Work layout. Verify single-target, combined and parallel builds,
  unchanged rebuilds and changed DLL or external-file inputs. Confirm a small
  test never acquires unrelated editor deployments.
- [x] Compare registry, compile commands, CTest properties and effective
  deployment edges with Stage 0. Exercise normal selection, case filtering,
  isolation and domain selection. Verify qualification and characterization
  admission through metadata and selection probes.

#### Stage 3 evidence and handoff

Windows x64, Debug, working tree based on `3e8eec736`. Logs and the parity
script are under `Build/nt3/`. The comparison uses the Stage 0 Editor manifest
and the Game configuration captured immediately before the cutover.

- Capture now expands unseen nodes per declaration scope. The flat check
  compares both raw link properties and published files. The shared resolver
  records unsuccessful lookups, including names inside expressions. If any
  becomes visible or an input changes, capture restarts from the current
  roots. This rechecks dynamic inputs without evaluating stale nodes. A
  fixture covers an expression that becomes target-bearing after its last
  use and a runtime file added and removed on a descendant.
- The registry batch supplies the plan. CMake validates references, creates
  writers at workspace scope and attaches the selected dependencies before
  generation. Binary stamps moved to the workspace binary directory. Test
  discovery and Data and Work handling stay in the declaring directory.
- Before the separate ownership fix, `pre-move.py` matched registry and
  compile commands after build-root normalization. After the fix,
  `verify.py` verified that the only compile command difference in both
  presets was `DockLayoutTests.cpp` moving from the MonaCore boundary
  to `MonaViewportTests`. The old target could not include Mona's
  `Docking/TabManager.h` and blocked `test all`.
- Editor matched 172 linked and runtime-only results, 53 actual Ninja
  writer commands and 3,099 dependencies, 168 whole-target and
  140 case registrations including labels, locks, scheduling and work paths.
  Game matched 78 targets and their deployment edges. Neither default graph
  reached tests or writers. Editor `build all` passed.
- `GameplayTagsTests` deployed only Core, GameplayTags and TracyClient.
  Building it alongside `TextureTests` in parallel and repeating the command
  left no work. In the standalone fixture, changing the shared library and
  external file updated both copies. Destination hashes matched the inputs
  and the next invocation had no work.
- DevTool passed the five ordinary `@gameplay` targets, a case filter for
  `FGameplayTagNameTests.ValidatesNativeNamesBeforeInterning` and all 16
  isolated GameplayTags cases. Exact list queries preserved the kinds of
  `CoreConcurrencyQualificationTests` and `NativeTestIsolationCharacterizationTests`.
  No special execution was requested.
- The disabled-testing configuration emitted no native-test registry, graph
  or deployment rules. The DBT suite and DevTool registry, build registry
  and action probes passed all 174 pytest cases. Warm Editor Configure took
  3.9 s in `ed.log` and 4.2 s in `all-final.log`, compared with the Stage 0
  median of 6.3 s. Load differed. These samples establish no speedup claim.
- `test all` built all ordinary targets and passed 133 of 138 CTest entries,
  including both infrastructure fixtures. `EditorShellTests`, `EditorHostToolTests`,
  `ContentBrowserWorkflowTests` and `MonaViewportTests` failed the same six
  cases at the same assertions with both sets of rules. `legacy.log` used
  the five production CMake files from `a86f33d72` with the separate grouping
  fix. `full.log` used the Stage 3 rules. `EditorOperationTests` failed in
  the earlier 135-target run and legacy control, then passed in the full run.
  `CoreConcurrencyTests` timed out waiting for `SecondStarted` in the full
  run and passed the standalone rerun in `core-retry.log`.
- Windows results do not cover macOS dylib loading and discovery. Validate
  an ordinary target and host-policy fixtures on macOS before final acceptance.
  Keep the ungrouped graph for the Stage 4 timing comparison.

### Stage 4: Evaluate grouping and close the migration

Requires the ungrouped Stage 3 implementation as a control.

- [x] Prototype shared aggregate targets only for identical deployment sets
  in the same destination scope. Inspect generated Ninja order, PCH and link
  dependencies for flattening. Retain grouping only if measured generation
  cost or graph size improves without extra copies or broader dependencies.
  Otherwise remove the prototype and record the result.
- [x] Repeat Stage 0 comparisons including DBT startup, serialization and
  plan application. Require a repeatable reduction in warm configuration
  cost beyond measured noise and no material regression in generation,
  targeted builds or no-op rebuilds. Investigate regressions before completion.
- [x] Update [Build System](../Development/Build/BuildSystem.md) and
  [Native Test Authoring](../Development/Build/NativeTestAuthoring.md) with
  final ownership and ordering. Remove temporary comparison paths and retain
  focused regression fixtures.

#### Stage 4 evidence and handoff

Retain grouping. DBT groups only identical complete sets with at least two
writers and two consumers. Writer identity includes the destination.
CMake emits one command-free target per group. The private v2 deployment
plan is 94,268 bytes in Editor, down from 216,691. It omits the diagnostic
runtime lists. The standalone comparison hook and linked-closure output
were removed. Tests check the graph resolver directly.

Windows x64 Debug, working tree based on `a391bf28b`, Stage 0 toolchain and
16 jobs. Artifacts are in `Build/nt4/`. The first experiment rotated the
pre-migration rules from `f1ae12d97`, Stage 3 and a grouping prototype across
three rounds, keeping the current source inventory. The second compared
Stage 3 and the final implementation in three paired rounds with reversed
order in the middle round. Configure includes the DBT process, graph and
plan serialization and rule application. Fresh runs used `--fresh` in a
separate build tree. Timings exclude tracing and report CMake medians in
seconds with observed ranges.

| Implementation | Warm Configure | Warm Generate | Fresh Configure | Fresh Generate |
| --- | ---: | ---: | ---: | ---: |
| Pre-migration | 4.1 (4.1–4.2) | 4.8 (4.7–4.9) | 6.4 (6.2–6.4) | 4.7 (4.7–4.8) |
| Stage 3, first experiment | 4.0 (3.9–4.0) | 4.9 (4.9–5.1) | 6.0 (5.9–6.7) | 4.7 (4.6–8.7) |
| Prototype | 3.8 (3.8–3.8) | 4.8 (4.7–5.4) | 6.3 (5.9–6.5) | 4.7 (4.7–4.9) |
| Stage 3, paired | 3.9 (3.8–3.9) | 4.7 (4.7–4.7) | — | — |
| Final | 3.7 (3.7–3.7) | 4.6 (4.6–4.7) | 5.9 (5.8–6.0) | 4.7 (4.6–4.7) |

Warm configuration improved in all three pairs. The 0.2 s median reduction
includes protocol cleanup. Fresh final runs followed the rotation and their
ranges overlap the Stage 3 samples. Generation varied with load. Avoid
extrapolating these results to clean compilation or other hosts.

- `check.py` expanded order, PCH and link edges for every Editor target in
  all 27 graphs. The 53 copy commands and 3,099 effective dependencies
  remained intact. The 27 groups serve 126 targets and contain 486 writer
  references. Order and link references each fell from 3,099 to 1,179.
  PCH flattened all writers and added 126 group references. Warm
  `build.ninja` still fell from 12,413,616 to 12,261,073 bytes despite
  growing from 4,695 to 4,722 rules.
- Switching to and from legacy stamps sometimes scheduled an extra Assimp
  copy check. CPU samples reached 97% in that experiment. For the final
  comparison each variant first built the same four targets together to
  prime deployment, then used the Stage 0 single-object method. Each of
  24 incremental builds compiled one object and relinked without extra
  copies. All 24 immediate repeats reported no work. Values below are
  median DevTool Build seconds across three runs per cell.

| Target | Writers | Grouped | Stage 3 incremental / no-op | Final incremental / no-op |
| --- | ---: | --- | ---: | ---: |
| GameplayTagsTests | 3 | No | 1.47 / 0.80 | 1.47 / 0.77 |
| TextureTests | 27 | No | 1.96 / 0.94 | 2.02 / 0.91 |
| CoreUtilityTests | 2 | Yes | 1.68 / 0.79 | 1.63 / 0.77 |
| AssetEditorFamilyTests | 32 | Yes | 1.83 / 0.95 | 1.75 / 0.93 |

The TextureTests increase lies within the final 1.92–2.04 s range.
Its order, PCH and link lines were byte-identical across all six paired
graphs. The measurements show no consistent targeted build regression.

A separate trace around the registry batch measured 218 ms for the DBT
process including startup and output serialization and 174 ms for CMake plan
application. These samples are for attribution only. `runs.csv`, `stats.py`,
`graphs.log`, `texture.py`, `trace.jsonl` and the individual logs record the
measurements.

- Editor and Game matched the Stage 3 registry and compile commands.
  `verify.py` confirmed the Stage 0 effective deployment edges, copy pairs
  and discovery policies, allowing the previously recorded DockLayout move.
  Neither default graph reaches the test groups. `build all` and the
  disabled-testing configuration passed. The shorter Ninja link line for
  `ShaderBuildQualificationTests` no longer used a response file. A build
  of this target passed without executing qualification cases.
- The runtime fixture verifies that two consumers share one group and a
  superset uses its own dependencies. Building the group after changing
  both the DLL and external file produced matching hashes and no work on
  immediate repeats. All 175 DBT and selected DevTool pytest cases passed.
- `test all` passed 134 of 138 entries including both infrastructure fixtures.
  The same six assertions in `MonaViewportTests`, `EditorShellTests`,
  `EditorHostToolTests` and `ContentBrowserWorkflowTests` failed in the
  Stage 3 and legacy logs. `CoreConcurrencyTests` passed this time. No new
  failures were observed. macOS loading and discovery remain unverified.

## Acceptance evidence

Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows and [execution contract](../Development/Build/NativeTests.md).
At cutover, run the ordinary native suite on Windows because every test's
runtime inputs and discovery order are affected. Verify editor and game
configuration parity for capability filtering, and check the default build
still excludes tests. On macOS validate shared dylib loading and discovery
with a representative ordinary target and host-policy fixtures. Keep optional
application and GPU execution subject to their existing admission rules.

Record the tested revision, preset, platform, selections, comparison results
and outstanding gates here. Keep raw manifests, timings and logs under
`Build/` or in retrievable CI artifacts. Apply the
[result reuse policy](../Agents/Testing.md#choose-execution) to final inputs.

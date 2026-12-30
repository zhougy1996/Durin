# Cook Output and Deployment Layout Plan

Summary: Separate disposable Cook work, committed content and deployment evidence while preserving Game delivery and virtual asset paths.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stage 0 completed on macOS arm64 at `dcc508e0e`. Debug and Release
`Build/CrashProbe/Final{Debug,Release}` each had 48 delivery files matching
ZIP bytes, valid completion hashes, 67 evidence files and an original
manifest matching the corresponding ExportCook tree (419/418 files).
Historical commands and revision were unavailable. Fresh Debug-host runs
of `bash Build/CookLayout/baseline.sh traced` used both Sandbox Game
receipts, each with Water enabled and disabled. All four succeeded with
the expected selection. Inventories, sizes, hashes and reproduction scripts
are under ignored `Build/CookLayout/`. For the disabled project, copy the
workspace inputs and executable under one isolated root and set the child
`DYLD_LIBRARY_PATH` to its editor runtime directory. Absolute build RPATHs
otherwise load a second AssetForgeBuiltins image during module startup.

The integrated crash export changes are present. The visible concurrent
Metal work changes backend internals only. No competing changes to the
files below were found in the local worktrees or visible active tasks.
Windows execution and remote work outside this view remain unverified.

Stage 1 validated on macOS arm64 Debug at `f1b0cf1b1`. DurinAssetTool, DurinExportTool, matching SandboxGameReceipt
and GameExportContractTests passed. In `Build/CookLayout/work2`, cold, warm
and fresh-root runs had identical manifests, distinct logs and DDC hits of
55/161, 91/91 and 161/161. The old receipt failed before cache initialization.
An isolated read-only Sandbox without Water succeeded with both overrides.
An alias into Cook and overlapping export working roots were rejected.

Stage 2 validated on macOS arm64 at `51541b4b6`.
All eight Debug Editor targets passed (AssetCookTests, AssetRuntimeLifecycleTests,
AssetPackageTests, CookFunctionalTests, GameExportContractTests, MaterialCookTests,
StaticMeshTests and TextureTests), plus five component recipe tests.
Debug and Release SandboxGameReceipt and Debug ExportComponent built.
Across all four baseline selections, 17 files per run matched byte-for-byte
including registry, packages, bulk and shaders. Snapshot selections matched
and identities bound the new receipts. Standalone Stage and an explicit
reuse ZIP matched the workspace payloads. See `Build/CookLayout/final2.xml`,
`clean-baseline.sh`, `compare.py` and `stage2.sh` in the same directory.

Isolated Stage exposed missing built-in plugin metadata, Mach-O loader aliases
and Vulkan's imported UNKNOWN target. Component assembly now includes those
declared inputs. Both Mac tools prefer colocated images. The copied prebuilt
component completed export in a Unicode temporary path with reads of the
checkout and Vulkan SDK denied. All four final Cooks ran without a dyld
override. The initial override above was used only for the old baseline.
Windows-only test sources are migrated but unexecuted on this host.

Stage 3 passed on both platforms. On macOS arm64,
`51541b4b6` plus this stage's GameExport fallback and test passed
GameExportContractTests. A Debug Editor ExportComponent exported Sandbox
with automatic build and Cook, archive enabled, and fresh Debug and Release
default roots. Both archives were extracted with ditto into a temporary
Unicode path with spaces. With checkout reads denied, each loaded Water
and MetalRHI, presented frames, completed 30 ticks and exited normally.
The archive, runtime manifest, declared files, selected receipt, full Cook
manifest and evidence hashes matched. Release explicit reuse produced
identical Runtime.json. Source Debug Game also passed 30 ticks using
`--cook-root` after building SandboxPluginBuild. A file blocking the export
parent failed clearly. A v3 Cook was rejected without changing its manifest.
See `Build/CookLayout/{stage3.xml,FreshDebug,FreshRelease,relocate.log,direct.log}`.
Game Export Pipeline retains Editor acceptance. Worker protocol, destination
selection and evidence distribution are unchanged. No Windows runner was
available on this Darwin arm64 host.

Stage 3 review fixes on top of `066618363` passed macOS arm64 Debug
AssetCookTests, DerivedDataCacheTests, GameExportContractTests and
CookFunctionalTests (`Build/CookLayout/review-final.xml`) and all five Python
component tests. The Debug Game Water Metal qualification target compiled.
GPU execution was outside this fixture-only change. A fresh Sandbox Game
Cook and warm repeat using the rebuilt Debug receipt produced identical
manifest bytes. The prebuilt worker exported from a Unicode path with spaces.
All 18 content files matched across workspace, bundle and delivery, and
the evidence retained the original manifest. See `Build/CookLayout/review-*.log`.

### Stage 3 Win64 qualification

Tested Sandbox Debug x64 at `d256c75e15` with Water enabled and disabled.
The [receipt qualification](../../GameReceiptSimplification.md#stage-4-win64-results)
records the shared Editor tests. AssetCookTests covered the Äpfel → äpfel
package and bulk rename. One Cook and three cache symlink tests skipped
for missing privileges. Separately, Stage rejected a real NTFS junction
from Content/Game to another Cook tree. Both Water selection mismatches
failed. Copying Debug Cook with a Release receipt failed before publishing
a manifest. The Debug Game CookedWaterBodiesDemoTests target passed on
GTX 1060 6GB, Vulkan 1.4.312 (`20261230-113504-101429-14052-ctest.log`).
Pointed `DURIN_WATER_DEMO_COOK_DIR` at a separate 16-package Cook rooted
at `/Game/Levels/WaterBodiesDemo` and `/Engine/Materials/DefaultMaterial`.

**Revised Win64 acceptance.** CDB recorded a Windows activation context
failure and a driver failure in nvoglv64.dll on long executable paths.
The temporary junctions and second process tested in `4ca413fd0` have
been retired. The [deployment limit](../../../Runtime/Application/GameDeployment.md#startup-modes)
supersedes the earlier long executable path probes.

Tested the replacement over `4ca413fd0` on Win64 x64 Debug. Source export
and standalone Stage accepted 200 UTF-8 bytes and rejected 201 in preview
and execution without creating the rejected destinations. The installed
prebuilt worker passed the same execution boundary. Cook produced 11
packages with file paths up to 330 characters. Both operations reused
that workspace without changing its bytes. Extracting Game.zip into a new
Unicode path with spaces put Sandbox.exe at exactly 200 UTF-8 bytes.
Direct launch and RunGame.bat both loaded Water and Vulkan, completed
30 ticks with a system-only PATH and exited cleanly. The delivery matched
the original before and after launch. Archive and runtime manifest hashes
matched the marker. Automatic builds verified Water disabled and restored.
See `Build/R4/budget.py`, `sealedcap.py` and `Cap*` logs.

Editor DurinLauncher, ExportComponent and SandboxGameReceipt built.
DeploymentBootstrapTests, AssetCookTests, PluginResolutionTests,
GameExportContractTests and CookFunctionalTests passed 148 cases.
Two symlink cases skipped for missing host privileges
(`20261230-121343-028071-17320-ctest.log`). CookedWaterBodiesDemoTests
passed on the same GPU (`20261230-121410-215749-26868-ctest.log`).

The earlier macOS evidence covers the unchanged Mac executable layout,
startup and archive behavior. The new path limit selects Win64 only.
No new macOS run was performed.

### Implementation decisions

- Replace the Win64 launch workaround with a 200 UTF-8 byte limit on the
  absolute deployed Game executable path. Check before allocation in both
  preview and execution. This keeps the launcher single-process and leaves
  Cook and content paths independent. Relocation must respect the same limit.

- Projects owns shared Game target path selection. AssetTool and GameExport
  use absolute cache and log parent overrides via `DURIN_COOK_DDC_ROOT` and
  `DURIN_COOK_LOG_ROOT`. Append target identity to the cache and a GUID to
  logs. Preview computes paths without writes. Reuse needs no writable cache.
- Engine owns v4 manifest admission with distinct workspace and delivery
  magic values. Reject old Cook without migration or fallback, including
  explicit roots. A missing manifest permits initial publication. An existing
  unreadable or invalid one requires a fresh root. No current plugin collides
  with the reserved shader directory. Launch selects the layout explicitly
  and passes the content root to mounts and RenderCore.
- GameExport verifies a snapshot of one manifest and its input bytes.
  Change the source between validation and copy via the progress callback.
  Use DurinExportTool to materialize the declared Cook for prebuilt assembly
  with the Engine decoder. Preserve standalone Stage and symbol handling.

## Goal

Make it possible to clean a Cook without losing reusable cache data, inspect
exactly what ships and relocate a delivery without a build tree. Keep the
[Cook transaction](../../../Runtime/Assets/Build/Cooking.md#output-transaction)
and [Game export workflow](../../../Editor/Guides/ExportingGames.md) authoritative.

## UE 5.8.4 comparison

Reference paths are relative to the UE source distribution's `Engine/Source/`.
The comparison covers loose Cook and ordinary staging. Zen storage and
platform-specific packaging can change the physical representation.

| UE source and behavior | Durin decision |
| --- | --- |
| `Editor/UnrealEd/Private/CookOnTheFlyServer.cpp` defaults to `Saved/Cooked/[Platform]` and keeps development registry data under `Metadata/`. | Use project-owned defaults with target isolation. Keep configuration distinct because export checks it. |
| `Editor/UnrealEd/Private/Cooker/CookSandbox.cpp` maps project and plugin paths into the sandbox. | Preserve Durin's virtual mounts and package names. Resolve storage paths in one place instead of mirroring source trees. |
| `Programs/AutomationTool/Scripts/CopyBuildToStagingDirectory.Automation.cs` separates `Saved/StagedBuilds` from Cook and supports packaging under `Content/Paks/`. | Keep staging manifest-driven and independent of archive creation. Retain the existing explicit export destination and loose delivery contract. |

## Selected layout

For source projects the Game default is
`<Project>/Saved/Cooked/<Platform>-<Architecture>/<Configuration>/`.
Use the selected Game target identity even when the host is a Debug Editor.
Preserve explicit request, backend override, then default precedence. Direct
Cook callers retain their explicit root without an extra target suffix.

```text
<CookRoot>/
  CookManifest.bin
  Content/
    Engine/
    Game/
    <PluginMount>/
    Shaders/ShaderLibrary.dslb
    CookedRegistry.bin
    RuntimeCook.json
  Metadata/
    CookState.bin
    ExportEvidence.json
```

Only selected assets appear. Keep plugin mount names as existing relative
paths under Content to avoid a second plugin migration. Reserve internal names
and reject ambiguous paths before writing. Keep package and bulk siblings
together. The committed manifest names files relative to CookRoot. State binds
the exact manifest and stays outside its entry list.

The asset-tool host owns writable working paths. Default to project-local
`DerivedDataCache/Cook/<TargetIdentity>/` and `Saved/Logs/Cook/<RunId>/`.
Provide isolated roots for CI, read-only projects and tests. Keep the cache
separate from Editor and other targets until their owners demonstrate key
compatibility. Cleaning a Cook never removes these roots.

AssetTool validates Cook, cache and log roots for direct and export-driven
invocations. GameExport owns cross-checks against the invocation directory,
delivery, evidence and phase outputs. Both use one path resolver with explicit
target and override inputs. Before an automatic build, use the selected Game
product for preflight. Validate required target inputs before opening Cook
logs or caches. Direct Cook validates a receipt only when explicitly supplied.
[Cook compatibility migration](../../CookCompatibilityRemoval.md) preserves both
manifest layouts and defers product binding to Stage.

GameExport owns Stage and archive projection. Keep `Delivery/Runtime.json`,
`Binaries/`, `Config/`, `Licenses/` and `Content/` in their existing delivery
locations. Strip exactly the Cook `Content/` prefix from runtime manifest
entries relative to `Delivery/Content/`. Generate its manifest there and
retain original Cook evidence under `Delivery.evidence/` outside the archive.
Preserve completion hashes and publish the completion marker last.
Low-level `stage` keeps its unwrapped destination and sibling evidence directory.

Every successful Stage must use one committed Cook generation for its
runtime files, projected manifest and original evidence. The writer lock
alone ends too early to guarantee this. Bind the original manifest bytes at
admission and verify copied bytes against that manifest. Never reopen the
live manifest to populate evidence. Apply the same consistency rule when
assembling a prebuilt component.

## Admission and comparison criteria

| Input | Allowed use after migration |
| --- | --- |
| Legacy flat Cook workspace | Reject reuse, direct Cook launch and new staging. Diagnose a fresh-root recook and leave the old tree untouched. |
| New committed workspace | Admit direct Cook launch, incremental reuse and Stage with their respective target and integrity checks. Require matching state for incremental reuse. |
| Prebuilt Cook input | Admit compatible Stage reuse from the committed manifest and its declared files, including export evidence. No incremental state or offline Cook is required. |
| Projected delivery | Launch through the deployment contract. Reject as a Cook workspace or staging source. Existing deliveries keep their matching executable and files. |

Compare Stage 2 against the Stage 0 baseline by logical identity. Record
the source inputs, tool versions, target and receipt for each side.

| File class | Acceptance criterion |
| --- | --- |
| Packages, bulk and shader library | Match byte hashes for unchanged inputs and producer settings. Isolate unrelated producer changes with a controlled rerun. |
| Cooked registry | Match ordered logical package identities, associated package digests and bulk relationships. |
| Runtime snapshot and export evidence | Compare project, plugin closure, mounts and target semantics. Validate build identity, compatibility and receipt hashes against each run's own inputs. |
| Manifest and state | Verify layout, sorted unique entries, sizes and digests, exact state-to-manifest binding and the runtime projection. Compare no-op timestamps within one layout. |

## Parallel work boundaries

| Concurrent owner | Interface to preserve | Condition for proceeding |
| --- | --- | --- |
| UI and [Game Export Pipeline](../../GameExportPipeline.md) | Editor actions, progress, worker protocol and destination selection | Exercise existing direct and DevTool clients. Leave Editor acceptance to that plan. |
| Renderer and [Metal cooked libraries](../../MetalCookedLibrariesAndLoadPreparation.md) | Shader library bytes, logical relative path, loading and readiness | Use an existing library as opaque input. Wait for changes to the same path consumers to land. |
| Import and [texture work](TextureFormatAndDDSImport.md) | Source discovery, package formats, registry semantics, DDC keys and providers | Change host root selection only after checking cache ownership. Defer overlapping Cook publication changes. |
| [Crash symbolication](../../MacOSNativeCrashSymbolication.md) | Mach-O inspection, UUIDs, symbol receipts and evidence | Integrate the current GameExport changes before editing shared staging code. Preserve symbol evidence and its distribution policy. |

Before each implementation stage compare the intended files and contracts
with current integration changes and active work on the other machines.
Record unresolved overlap here and defer the affected stage. A clean local
diff alone cannot establish ownership. Do not add parallel serializers,
alternate export workers or temporary readers to bypass a dependency.
App bundles, signing, containers, patches and shared DDC policy are separate work.

## Implementation Stages

### Stage 0: Capture the Mac baseline and confirm ownership

- [x] Inspect existing Sandbox Debug and Release outputs read-only. Record
  revision, target, plugin selection, commands, file classes, sizes, hashes
  and differences between committed Cook, delivery, evidence and ZIP. Keep
  raw inventories under ignored `Build/`. Collect plugin-enabled and disabled
  baselines for the comparisons above. Flag missing cases or provenance
  for a fresh run before migration.
- [x] Trace root selection and relative path consumers across all projects
  in `Durin.dworkspace`, including direct cooked launch, reuse, tests and
  scripts. Identify hard-coded paths and any plugin names colliding with
  reserved directories. Check installed and read-only project behavior.
- [x] Name the shared path resolver's owner, define target identity and
  override transport, and record preflight order for preview, auto-build,
  direct Cook and reuse. Confirm that a clean build needs no prior receipt.
- [x] Specify the manifest version and layout discriminator for the admission
  table. Trace registry, package, bulk and shader lookup in both layouts.
  Define how an empty root differs from a corrupt or incompatible workspace.
- [x] Choose a read lease or a verified snapshot for Stage and prebuilt
  assembly. Document the lifetime, failure behavior and how to coordinate a
  competing writer during tests. Identify the owner of manifest decoding
  for `Engine/Scripts/Build/export_component.py` without a second parser.
- [x] Record the owner and integration point for each shared file. Confirm
  default-root migration and the existing delivery compatibility boundary
  before source edits. Restrict tracked changes in this stage to this plan.

### Stage 1: Isolate cache and log lifetimes

Depends on Stage 0 and agreement with the GameExport and AssetTool owners.
Keep the existing Cook layout and default output location during this stage.

- [x] Run GameExport preflight before creating output or launching children.
  Keep preview free of writes. Validate AssetTool roots before initializing
  Cook logging or caches. Reject authored overlap, escaping aliases and
  destructive overlap in either direction. Preserve isolated overrides.
- [x] Exercise direct and export-driven overrides, a read-only project,
  Debug host with Release target, conflicting receipts and aliased roots.
  Verify GameExport preflight failures create no output and start no child.
  A receipt mismatch detected after build must leave Cook and DDC untouched.
- [x] Test cold Cook, warm Cook, deletion of only the disposable test Cook,
  then rebuild with retained cache. Compare declared payload hashes and cache
  diagnostics. Verify two isolated jobs cannot overwrite each other's logs.
- [x] Confirm failures leave previous committed files intact and no new cache
  or logs appear in the published tree. Leave legacy unowned files alone.

### Stage 2: Migrate committed paths and deployment together

Depends on Stage 1 and integration of overlapping Cook, launch, shader path
and GameExport changes. Land producers and consumers atomically.

- [x] Centralize logical-to-relative path mapping in the owning Cook layer.
  Keep Core independent of Engine. Migrate publication, reuse, direct cooked
  startup, export projection and all discovered consumers in one change.
- [x] Distinguish the new workspace layout explicitly at admission. Reject
  incompatible reuse with a fresh-root recook instruction before writing.
  Never guess by probing both trees or modify old deliveries in place.
- [x] Test each admission row, unknown versions and inconsistent layout tags.
  Verify the same virtual package and bulk resolve from workspace and
  delivery, with identical mount names and shader lookup.
- [x] Attempt a competing Cook commit between admission and copy, and between
  copy and evidence publication. Allow a lease to defer the writer. Require
  a complete verified generation or failure without a completion marker.
  Check the evidence manifest against the projected delivery and exercise
  cancellation while reading.
- [x] Replace recursive prebuilt Cook copying with the admitted manifest
  and its declared files. Exclude state, locks, stale and unowned files.
  Include declared assets under directories named `Logs` and
  `DerivedDataCache`. Stage offline from the relocated component without
  access to the original Cook or checkout. Reject missing or corrupt inputs.
- [x] Preserve single-writer locking, manifest-last commit, rollback and
  owned-file cleanup. Exercise cancellation between state and manifest,
  no-op timestamp preservation, missing bulk, corrupt registry, mismatched
  snapshots, path traversal, case collisions and unowned sibling files.
- [x] Apply the file-class comparisons above with plugins enabled and disabled.
  Check both standalone Stage and full export for correct relative paths,
  no doubled Content prefix and no working files in runtime output or ZIP.

### Stage 3: Switch defaults and qualify relocation

Depends on Stage 2. GameExport resolves defaults once for all clients.

- [x] Switch the source-project fallback. Verify override precedence, cold
  export and explicit reuse, Debug host to Release target, distinct target
  roots, writable overrides and diagnostics for inaccessible destinations.
- [x] Export Sandbox Debug and Release on macOS arm64. Extract to a new
  Unicode path with spaces, run without checkout or build access, verify
  plugin startup, assets, shader availability, 30 ticks and clean shutdown.
  Check the original evidence and final receipt hashes after relocation.
- [x] Share portable path and Game Cook admission rules, reject redirects
  and physical name collisions, separate cache validation from workspace
  inventory and migrate the Water Game fixture.
- [x] Run Windows x64 Cook and Stage checks with NTFS junctions, Unicode
  case-only renames, long content paths with spaces, Water enabled and
  disabled, the Vulkan Water fixture and mismatched prebuilt receipts.
- [x] Accept Win64 executable paths through 200 UTF-8 bytes and reject
  longer paths before writing output. Check preview, export, Stage, long
  resources and relocation with spaces, default manifest discovery,
  30 ticks and clean shutdown.
- [x] Update the owning Cook and export documentation with implemented
  defaults, cleanup ownership and recook guidance. Reconcile remaining
  dependencies with Game Export Pipeline and complete plan validation.

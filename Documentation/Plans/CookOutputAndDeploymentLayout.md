# Cook Output and Deployment Layout Plan

Summary: Separate disposable Cook work, committed content and deployment evidence while preserving Game delivery and virtual asset paths.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

Planning only. At `5b3f07e8f`, the export fallback is
`<GameArtifactsRoot>/ExportCook/<ProjectName>`. The Sandbox macOS arm64 Release
sample has `Engine/`, `Game/`, `Shaders/`, the registry, snapshots, state,
manifest, DDC and logs together. The asset tool explicitly selects those DDC
and log directories. Export already verifies declared files, projects the
manifest and excludes working data from `Delivery/Content/`. The sample
illustrates the layout only. Stage 0 records a reproducible baseline.

Only Stage 0 is ready for independent Mac work. Review identified three
integration risks. AssetTool receives no delivery destination, Stage can
reread the manifest after the writer lock is released, and prebuilt assembly
recursively copies Cook files with directory-name exclusions. The decisions
and baseline below remain open. No runtime or CLI behavior has changed.

## Goal

Make it possible to clean a Cook without losing reusable cache data, inspect
exactly what ships and relocate a delivery without a build tree. Keep the
[Cook transaction](../Runtime/Assets/Build/Cooking.md#output-transaction)
and [Game export workflow](../Editor/Guides/ExportingGames.md) authoritative.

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

For source projects the proposed Game default is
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
product for preflight. Before opening Cook logs or caches, validate the
completed Game receipt against that selection. Direct Cook resolves its
receipt first. A mismatch stops the operation before Cook writes.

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
| UI and [Game Export Pipeline](GameExportPipeline.md) | Editor actions, progress, worker protocol and destination selection | Exercise existing direct and DevTool clients. Leave Editor acceptance to that plan. |
| Renderer and [Metal cooked libraries](MetalCookedLibrariesAndLoadPreparation.md) | Shader library bytes, logical relative path, loading and readiness | Use an existing library as opaque input. Wait for changes to the same path consumers to land. |
| Import and [texture work](TextureFormatAndDDSImport.md) | Source discovery, package formats, registry semantics, DDC keys and providers | Change host root selection only after checking cache ownership. Defer overlapping Cook publication changes. |
| [Crash symbolication](MacOSNativeCrashSymbolication.md) | Mach-O inspection, UUIDs, symbol receipts and evidence | Integrate the current GameExport changes before editing shared staging code. Preserve symbol evidence and its distribution policy. |

Before each implementation stage compare the intended files and contracts
with current integration changes and active work on the other machines.
Record unresolved overlap here and defer the affected stage. A clean local
diff alone cannot establish ownership. Do not add parallel serializers,
alternate export workers or temporary readers to bypass a dependency.
App bundles, signing, containers, patches and shared DDC policy are separate work.

## Implementation Stages

### Stage 0: Capture the Mac baseline and confirm ownership

- [ ] Inspect existing Sandbox Debug and Release outputs read-only. Record
  revision, target, plugin selection, commands, file classes, sizes, hashes
  and differences between committed Cook, delivery, evidence and ZIP. Keep
  raw inventories under ignored `Build/`. Collect plugin-enabled and disabled
  baselines for the comparisons above. Flag missing cases or provenance
  for a fresh run before migration.
- [ ] Trace root selection and relative path consumers across all projects
  in `Durin.dworkspace`, including direct cooked launch, reuse, tests and
  scripts. Identify hard-coded paths and any plugin names colliding with
  reserved directories. Check installed and read-only project behavior.
- [ ] Name the shared path resolver's owner, define target identity and
  override transport, and record preflight order for preview, auto-build,
  direct Cook and reuse. Confirm that a clean build needs no prior receipt.
- [ ] Specify the manifest version and layout discriminator for the admission
  table. Trace registry, package, bulk and shader lookup in both layouts.
  Define how an empty root differs from a corrupt or incompatible workspace.
- [ ] Choose a read lease or a verified snapshot for Stage and prebuilt
  assembly. Document the lifetime, failure behavior and how to coordinate a
  competing writer during tests. Identify the owner of manifest decoding
  for `Engine/Scripts/Build/export_component.py` without a second parser.
- [ ] Record the owner and integration point for each shared file. Confirm
  default-root migration and the existing delivery compatibility boundary
  before source edits. Restrict tracked changes in this stage to this plan.

### Stage 1: Isolate cache and log lifetimes

Depends on Stage 0 and agreement with the GameExport and AssetTool owners.
Keep the existing Cook layout and default output location during this stage.

- [ ] Run GameExport preflight before creating output or launching children.
  Keep preview free of writes. Validate AssetTool roots before initializing
  Cook logging or caches. Reject authored overlap, escaping aliases and
  destructive overlap in either direction. Preserve isolated overrides.
- [ ] Exercise direct and export-driven overrides, a read-only project,
  Debug host with Release target, conflicting receipts and aliased roots.
  Verify GameExport preflight failures create no output and start no child.
  A receipt mismatch detected after build must leave Cook and DDC untouched.
- [ ] Test cold Cook, warm Cook, deletion of only the disposable test Cook,
  then rebuild with retained cache. Compare declared payload hashes and cache
  diagnostics. Verify two isolated jobs cannot overwrite each other's logs.
- [ ] Confirm failures leave previous committed files intact and no new cache
  or logs appear in the published tree. Leave legacy unowned files alone.

### Stage 2: Migrate committed paths and deployment together

Depends on Stage 1 and integration of overlapping Cook, launch, shader path
and GameExport changes. Land producers and consumers atomically.

- [ ] Centralize logical-to-relative path mapping in the owning Cook layer.
  Keep Core independent of Engine. Migrate publication, reuse, direct cooked
  startup, export projection and all discovered consumers in one change.
- [ ] Distinguish the new workspace layout explicitly at admission. Reject
  incompatible reuse with a fresh-root recook instruction before writing.
  Never guess by probing both trees or modify old deliveries in place.
- [ ] Test each admission row, unknown versions and inconsistent layout tags.
  Verify the same virtual package and bulk resolve from workspace and
  delivery, with identical mount names and shader lookup.
- [ ] Attempt a competing Cook commit between admission and copy, and between
  copy and evidence publication. Allow a lease to defer the writer. Require
  a complete verified generation or failure without a completion marker.
  Check the evidence manifest against
  the projected delivery and exercise cancellation while reading.
- [ ] Replace recursive prebuilt Cook copying with the admitted manifest
  and its declared files. Exclude state, locks, stale and unowned files.
  Include declared assets under directories named `Logs` and
  `DerivedDataCache`. Stage offline from the relocated component without
  access to the original Cook or checkout. Reject missing or corrupt inputs.
- [ ] Preserve single-writer locking, manifest-last commit, rollback and
  owned-file cleanup. Exercise cancellation between state and manifest,
  no-op timestamp preservation, missing bulk, corrupt registry, mismatched
  snapshots, path traversal, case collisions and unowned sibling files.
- [ ] Apply the file-class comparisons above with plugins enabled and disabled.
  Check both standalone Stage and full export for correct relative paths,
  no doubled Content prefix and no working files in runtime output or ZIP.

### Stage 3: Switch defaults and qualify relocation

Depends on Stage 2. GameExport resolves defaults once for all clients.

- [ ] Switch the source-project fallback. Verify override precedence, cold
  export and explicit reuse, Debug host to Release target, distinct target
  roots, writable overrides and diagnostics for inaccessible destinations.
- [ ] Export Sandbox Debug and Release on macOS arm64. Extract to a new
  Unicode path with spaces, run without checkout or build access, verify
  plugin startup, assets, shader availability, 30 ticks and clean shutdown.
  Check the original evidence and final receipt hashes after relocation.
- [ ] Run the affected Windows x64 Cook, staging and relocated launch checks
  after integration. Record tested revisions, selections and outstanding
  platform gaps. Keep acceptance open until both platforms pass.
- [ ] Update the owning Cook and export documentation with implemented
  defaults, cleanup ownership and recook guidance. Reconcile remaining
  dependencies with Game Export Pipeline and complete plan validation.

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

Only Stage 0 is ready for independent Mac work. Implementation depends on
the ownership checks below. No runtime or CLI behavior has changed.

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

GameExport owns Stage and archive projection. Keep `Delivery/Runtime.json`,
`Binaries/`, `Config/`, `Licenses/` and `Content/` in their existing delivery
locations. Strip exactly the Cook `Content/` prefix from runtime manifest
entries relative to `Delivery/Content/`. Generate its manifest there and
retain original Cook evidence under `Delivery.evidence/` outside the archive.
Preserve completion hashes and publish the completion marker last.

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
  raw inventories under ignored `Build/`. Flag missing provenance for rerun.
- [ ] Trace root selection and relative path consumers across all projects
  in `Durin.dworkspace`, including direct cooked launch, reuse, tests and
  scripts. Identify hard-coded paths and any plugin names colliding with
  reserved directories. Check installed and read-only project behavior.
- [ ] Record the owner and integration point for each shared file. Confirm
  default-root migration and the existing delivery compatibility boundary
  before source edits. Restrict tracked changes in this stage to this plan.

### Stage 1: Isolate cache and log lifetimes

Depends on Stage 0 and an uncontested asset-tool host path. Keep the existing
Cook layout and default output location during this stage.

- [ ] Resolve and validate all writable roots before initializing logging or
  caches. Reject authored overlap, aliases escaping ownership and destructive
  overlap between working, Cook and delivery roots. Preserve isolated overrides.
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
- [ ] Preserve single-writer locking, manifest-last commit, rollback and
  owned-file cleanup. Exercise cancellation between state and manifest,
  no-op timestamp preservation, missing bulk, corrupt registry, mismatched
  snapshots, path traversal, case collisions and unowned sibling files.
- [ ] Compare logical package sets, payload hashes, mounts and runtime paths
  against Stage 0 with identical inputs. Verify plugin enabled and disabled
  cases, no doubled Content prefix and no working files in Delivery or ZIP.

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

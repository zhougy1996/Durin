# Plugin Metadata And Selection

Summary: Define plugin descriptors, project dependencies, startup choices, source builds, frozen startup, and cooked Game deployment.

Modules: Projects, Core, Engine, ShaderBuild, MainFrame

Last reviewed: 2026-12-28

## Implemented Boundary

Projects depends only on Core and exposes the value-only `ResolvePlugins`
query. The [DurinBuild library](../../Engine/Source/Programs/DurinBuild/durin_build/plugin_config.py)
owns the Python resolver `durin_build.plugin_config.resolve_plugins`. DevTool
adapts its errors through `workspace.plugins.resolve_plugins`. Neither
resolver builds, loads native code, registers types, or publishes mounts.

Projects now owns project admission, the current-project context, history
persistence, and edit-session ownership in `Project/Project.h` and related
headers. The former Core `Misc/Project*.h` entry points have been removed and
their consumers now depend on Projects. The project manager/descriptor APIs are
introduced in `Interfaces/IProjectManager.h` and `ProjectDescriptor.h`.
Projects does not change `EnabledRootModules`. Launch has a
build dependency on Projects so the module belongs to both runtime variants;
Launch admits the frozen native selection before mount and renderer setup;
the host executes its module phases before their consumers. Content mounts,
early authored shader roots, and layered defaults are integrated.
MainFrame provides restart-required plugin management. macOS source builds publish
Runtime plugin libraries for Game and both Runtime and Editor libraries for
Editor. Win64 and macOS arm64 cooked Games use the
[Game export pipeline](../Runtime/Application/GameDeployment.md).

Core no longer parses project fields. Projects supplies validated mount values
through Core's mount mechanism. Ordinary project admission, status/history
inspection, and native plugin selection share FProjectDescriptor. Launch selects
interactive history restoration and executes deferred relaunch after shutdown;
Game/tool admission does not restore editor history. MainFrame retains the
interactive recording/unsaved-work policy and Projects persists history values.

## Ordinary Project Management

Principal interfaces follow UE's names and result semantics. FProjectDescriptor
offers bool Load/Read/Save with an output failure reason. IProjectManager::Get()
offers bool LoadProjectFile, QueryStatusForProject/CurrentProject (status output),
LoadModulesForProject (ELoadingPhase), and SaveCurrentProjectToDisk. Save/edit methods provide an output
failure reason; GetLastError supplies diagnostics for load/status/module failures.
Native strings and descriptor formats remain Durin-specific. Public principal
interfaces are not constrained to std::expected; internal helpers may use it.

GetCurrentProject on the manager returns the requested descriptor. The separate
Project/Project.h context snapshot supplies effective paths and admitted module
roots to existing consumers. Descriptor edits mark pending state dirty;
saving atomically persists configuration without changing the active snapshot.
The manager owns both states; the context accessors delegate to it. Typed
descriptor fields are the persistent authority, including module selections,
mounts, schema annotation, and native-test root. Save validates and serializes
those fields without retaining a second JSON document. Startup choices are saved separately and never dirty the project descriptor.
Explicit false and removal of a startup override have different meanings.
Changing projects after ordinary root-module startup requires process restart.
ClearCurrentProject is for pre-startup/teardown safe points, not live switching.

Admission validates the complete descriptor, root selections, and mount values
before publishing path/context state. A failed load leaves the previous descriptor,
context, path, mount storage, and edit ownership intact. Queries parse detached
values and never replace registry storage or increment its revision. Core's pure
mount validator is shared with publication, which remains immutable. Manager
mutation/status operations are control-thread services; detached descriptor reads
do not require Engine, Renderer, editor UI, or Python.

Editor, Game, and the standalone asset tool delegate ordinary root loading to
LoadModulesForProject at their existing pre-content points. Ordinary project
roots use Providers; other phase calls do no ordinary-root work. Plugin phase
execution follows the startup contract below. RelaunchEditorForProject
returns void because it only queues a request and asks the host to exit. Launch
consumes it once and reports actual process-launch failures outside Projects.

## Descriptor v1

Declare engine plugin descriptor paths in `Engine/BuiltinPlugins.json`, relative
to `Engine/Plugins`. The build and runtime use the same list. The selected
project discovers `.dplugin` files beneath its own `Plugins` directory.
A descriptor directory owns one plugin and ends recursive discovery. Reject multiple descriptors
in one root, case-insensitive duplicate plugin/module IDs, and module names
colliding with supplied project modules. Source paths must stay beneath their
owner, including the final consumed module file. Discovery rejects symbolic
plugin search directories and junction aliases; unconsumed content/build trees
are not audited.

```json
{
  "SchemaVersion": 1,
  "Id": "Water",
  "DisplayName": "Water",
  "Version": "1.0",
  "Dependencies": ["Environment"],
  "Content": "Content",
  "Shaders": "Shaders",
  "Configs": "Configs",
  "Modules": [
    {"Name": "Water", "Path": "Source/Water", "Host": "Runtime", "Phase": "Providers"},
    {"Name": "WaterEditor", "Path": "Source/WaterEditor", "Host": "Editor", "Phase": "EditorReady"}
  ]
}
```

SchemaVersion and Id are required. Absent/empty Modules declares a content-only
plugin. Optional DisplayName and Version are nonempty metadata strings. Content,
Shaders, and Configs are optional contained relative directories; absent roots
declare no corresponding data. Declaration does not create or publish roots.
Path names a directory containing `<Name>.dmodule`, whose ModuleName must match.

Host defaults to Runtime; Phase defaults to Providers. Plugin/module Platforms
is an optional identifier list: absent/empty means unrestricted, otherwise match
the requested platform exactly. Target variants are DurinEditor and DurinGame;
Editor modules are excluded from Game. Runtime cannot use EditorReady.

The structural authority is
[`durin-plugin.schema.json`](../../Engine/Source/Programs/DurinBuild/schemas/durin-plugin.schema.json).
Semantic checks additionally enforce ownership, dependency, and phase rules.

## Project Dependencies And Startup Configuration

The project descriptor declares required plugin providers, not optional startup choices:

```json
{"ProjectName": "Example", "PluginDependencies": ["Water"]}
```

These dependencies and their transitive plugin providers are required at startup.
The Plugins window marks them **Required by project** and prevents disabling them.
Ordinary project module/link edges remain in `.dmodule`; `PluginDependencies`
declares the project-level requirement for those providers. A project module's
edge to a selected plugin requires a direct project declaration; an optional
startup request cannot satisfy an undeclared structural dependency.

Optional startup requests live in the project's version-controlled
`Configs/Plugins.json`, independently of `.dproject`:

```json
{"Plugins": {"Water": true, "UnusedTools": false}}
```

An absent file or empty object supplies no optional requests. Values must be
boolean. Unmentioned plugins are inactive unless required by a selected plugin
or the project. An explicitly disabled optional dependency leaves its requested
consumers inactive; their true requests remain saved. The selection manifest
reports these requests in `InactivePlugins` with an ID and reason. Disabling a
project-required provider is invalid. Legacy `.dproject` `Plugins` fields must
be moved to the startup file; use `PluginDependencies` for required providers.

Startup choices never select build targets, enter build catalog inputs, or become
CMake configure dependencies. Startup selection fingerprints include a logical
`Startup/<ProjectName>` input, including an empty hash for an absent file. Changing
startup choices invalidates Cook/Stage selection without invalidating native builds.

Plugin `Dependencies` activates required plugins; `.dmodule` owns module/link
edges. A module edge to another plugin requires that plugin in its owner's
direct Dependencies. Transitive paths are checked edge by edge. Runtime plugin
modules cannot reach Editor plugin modules or existing project modules reachable
only from Editor roots. Existing project modules retain conditional editor
composition. Optional module dependencies never activate targets: they apply
only to independently enabled, eligible modules, matching existing DHT rules.
Required project-module paths into disabled plugins fail without activating them.
Diagnostics include the descriptor and traversed module/plugin chain.

## Frozen Native Startup

Launch calls IProjectManager::PreparePluginStartup before default mount
publication and renderer/shader initialization. Projects resolves the source
workspace and active project's descriptors and startup configuration, admits the inventory, and
freezes native membership. This is independent of later descriptor edits and
does not add another readiness state machine. The existing hosts execute these
dependency-ordered phases:

| Phase | Editor insertion point | Game insertion point |
| --- | --- | --- |
| Providers | `DEditorEngine::Start()` after AssetForgeBuiltins, before project roots | `FEngineLoop::PreInit()` after object class registration, before renderer startup |
| EngineReady | `DEngine::InitializeProject()` after native gameplay module loading, before the content scan | `DEngine::InitializeProject()` after native gameplay module loading, before content initialization |
| EditorReady | Synchronous workspace initialization, after LoadWorkspaceModules, before AddRegisteredEditorSubsystems/InitializeWorkspaces | Not admitted |

Game Providers run before the engine host exists. EngineReady modules can use
initialized host services in both builds. Modules supplying
types/subsystems needed earlier must choose Providers. Consumers cannot depend
on later-phase plugin providers, including through intermediate modules.
Existing project roots are Providers consumers for this check.

Shader-root declaration is descriptor-driven, before the initialization-time
shader registry freezes; it is independent of module startup callbacks. These
module hooks run at the points above. Projects prepares descriptor-derived resource roots in the same admission pass.
Content roots join the single immutable mount publication; ShaderBuild consumes
shader roots before freezing its registry. Pending descriptor edits cannot
replace these active roots.

## Canonical Selection And Build Inventory

[`durin-plugin-selection.schema.json`](../../Engine/Source/Programs/DurinBuild/schemas/durin-plugin-selection.schema.json)
defines target platform/variant, dependency-first plugins with Explicit/RequiredBy
reasons, dependency/phase-ordered modules with plugin owner, logical descriptor
inputs and hashes, and a fingerprint.

Canonical JSON uses UTF-8, sorted object keys, no optional whitespace, standard
JSON control-character escaping, and literal non-ASCII characters. Arrays have
resolver-defined deterministic order. Input Hash is 64-bit FNV-1a over exact
descriptor bytes, rendered as 16 lowercase hexadecimal digits. Fingerprint is
the same hash over canonical selection with Fingerprint omitted. Input-byte
changes, including line endings, intentionally invalidate selection. These are
change detectors, not native compatibility or authenticity checks.

Logical inputs are `Project/<ProjectName>`, `Project/<ProjectName>/<Module>`,
`Plugin/<Id>`, and `Plugin/<Id>/<Module>`. All inspected descriptors, including
inactive plugin metadata, contribute to the discovery snapshot. Plugin module
files are read only for selected plugins with eligible host/platform modules;
disabled/excluded module bytes do not contribute. Native results expose typed
Plugins and Modules; ManifestJson is their portable artifact projection. Absolute paths are
returned separately in Locations; relocation preserves selection when descriptor
bytes stay the same. Callers supply every workspace project for ownership/graph
validation, in addition to the automatically included engine and active project.

[`durin-plugin-build.schema.json`](../../Engine/Source/Programs/DurinBuild/schemas/durin-plugin-build.schema.json)
is the available-artifact contract for a project's configured plugin selection. Schema
version 2 replaces the selection-bound version 1; startup rejects version 1 with
a configure/build diagnostic. `Inputs` records logical descriptor paths and
hashes for discovered plugin metadata, eligible plugin modules, and ordinary
module descriptors. Project descriptor bytes and startup selection fingerprints
are excluded from artifact hashes; adding selected modules requires a build and
inventory republication before restart.

Native `Identity` contains EngineBuild, Platform, Architecture, Configuration,
RuntimeVariant, and ToolchainABI. Each binary records Module, Owner, a contained
relative Path, and RuntimeDependencies. Paths resolve beneath the inventory root.
The read-only `AdmitPluginBuild` API compares the six identity fields against
host-supplied values, then validates current selected plugin descriptor/module
hashes and ordinary module descriptor hashes against build inputs. Ordinary
module validation is conservative across the workspace; project override bytes
and inactive plugin metadata do not invalidate selected artifacts.

The inventory may contain more modules than startup selects. Admission checks
selected ownership, paths, required files and runtime dependency closure, and
returns only selected paths in dependency/phase order. Unused binary files may
be absent; extra entries do not grant loading permission. Duplicate module/path
entries, path escape and selected dependencies on unselected plugin binaries are
rejected. Publication occurs only after every check passes; failure preserves
the previous output. Admission does not authenticate binary contents or rebuild
missing/stale artifacts.

Source startup finds the inventory under the configured build directory's
`PluginBuild/<Project>/<Configuration>` directory. The host derives EngineBuild
from its engine version and the SHA-256 of its loaded Core library;
architecture/toolchain come from its compiled CMake configuration. The candidate
inventory never supplies the expected identity. Startup selection remains a
separate canonical artifact describing process policy.

Projects submits the selected plugin paths once during startup. Core rejects
relative plugin paths, duplicate names and collisions with [built module filenames](../Development/Build/BuildSystem.md#module-output-naming)
or existing module records. Projects starts each plugin at its loading phase. Unknown, disabled, and pending plugin names
cannot use fallback DLL lookup or override registration. Native dependencies come from the verified
inventory closure. Plugin records retain native code for process lifetime,
including factory/startup failures after native loading. Runtime unload is
rejected even if a plugin opts into dynamic reload. Existing module shutdown
calls run in reverse startup completion order after host consumers retire;
partial StartupModule failures call the module's own cleanup once.

Browser admission uses the same built module filenames and starts no
project plugins. Opening a project uses the existing unsaved-work/relaunch path;
LoadProjectFile and ClearCurrentProject cannot replace a frozen admission.
New staged Games use deployment-root `Runtime.json` v2 instead of this
source-admission path. Missing/invalid staged manifests fail without source
fallback. Existing old exports retain their own binaries and behavior. See
[Game bootstrap](../Runtime/Application/GameDeployment.md#startup-modes).

## Source Build Integration

DHT calls `durin_build.plugin_config.enumerate_plugin_build` for each workspace
project. The resolver discovers declared engine plugins and plugins under that
project, then selects every compatible plugin and its dependencies. Both build
enumeration and startup selection use `ProjectDescriptor.get_enabled_root_modules()`
for the engine and target project.

`PluginBuildResult` carries ordered module descriptors with their owning project,
plugin, host and phase. DHT registers each module under its declared owner, even
when several catalogs include the same engine plugin. It uses local descriptor
locations and discovery directories for CMake watches. Only `to_catalog()` output
is written to `PluginCatalog.json`, with the portable module records and input
hashes. Project descriptors are watched but excluded from the build hashes.

Disabled plugins are still compiled; Editor modules are excluded from Game.
Neither DHT nor CMake reads `Configs/Plugins.json` to construct the build graph.
Project `PluginDependencies` remain authored structural dependencies.

`owning_plugin` remains independent from `owning_project`; plugin modules do not
enter authored ModuleDirs or ordinary startup roots. Plugin dependencies can
bring ordinary non-root modules into the workspace build closure under their
original owners. Game filters out Editor plugin modules. Optional enablement conflicts affect startup selection only; they never remove
plugins from compilation targets.

Plugin modules use the existing add_durin_module, dependency/export metadata,
reflection generator, PCH, include, and linking paths. DHT emits a
`<Module>API.h` using the standard module export define. Native plugin modules
currently require Shared linkage. Generated metadata is under
`<Project>/Intermediate/Build/<Platform>/<RuntimeVariant>/Plugins/<Id>/<Module>`.
It is configuration-independent, like ordinary DHT metadata. Native binaries,
import libraries, and symbols additionally separate configuration and variant
under `<Project>/Binaries/<Platform>/<Configuration>/Plugins/<Id>/<RuntimeVariant>`.

CMake watches the engine plugin declaration, consumed descriptors, and project
plugin directory membership up to descriptor boundaries. A normal DevTool build
reconfigures when these inputs change. Startup configuration
edits do not trigger reconfiguration. Neither
existing metadata nor stale DLLs imply startup selection.

`<Project>PluginBuild` builds the project's available native plugin closure and publishes
`PluginBuild.json` and the declared shared-library
dependency files beneath
`Build/<preset>/PluginBuild/<Project>/<Configuration>/`. It participates in all
when compatible plugins are available. Publication runs when its build inputs or
binaries change, or when the inventory or a staged binary is missing.
Paths in the inventory are relative to this root.
EngineBuild currently combines the engine semantic version and built Core
binary SHA-256; ToolchainABI records compiler ID/version and pointer size.
Platform, architecture, configuration, runtime variant, and descriptor build
inputs are explicit. Publication is a build artifact operation, without startup
loading, content cooking, or a binary compatibility guarantee.

`<Project>GameReceipt` records the completed ordinary/native availability closure,
including dynamic modules, runtime data, catalog input fingerprints and plugin
binary/phase bindings. The receipt is regenerated when a recorded input or
product changes or when the receipt is missing. Source admission uses PluginBuild.
Export uses the completed target receipt. Startup-only selection changes preserve both build
inventories; GameExport projects the available receipt to the selected Runtime
plugin closure. Native membership and runtime files come from declarations, while
PE imports verify completeness. See
[build declarations and receipts](../Development/Build/BuildSystem.md#game-deployment-declarations-and-completed-receipts).

The repository-owned [fixture](../../Engine/Tests/Fixtures/Plugins/README.md)
qualifies a reflected asset, a dependent plugin subclass, an Editor companion,
and a content-only plugin with exported calls across plugin DLLs.

## Plugin Content, Shaders, And Configuration

`GetActivePluginResources` exposes the resource snapshot frozen by
`PreparePluginStartup`. `ResolvePluginResources` prepares a value-only candidate;
invalid/missing resource directories, canonical escapes, or unselected required
dependencies preserve the caller's previous output. Declared Content, Shaders
and Configs paths are relative to the plugin descriptor directory and must name
contained directories. Resource paths may change physically without changing
logical plugin/module/asset identity.

Content uses `/Plugins/<Id>/`, is auto-scanned, and joins project mount
definitions before the existing single publication transaction. The editor
allows edits in all active source plugin mounts, regardless of descriptor
location. Game and staged runtime mounts are read-only. The
combined default/project/plugin definitions receive the existing collision,
canonical overlap and containment validation. `/Game/` can reference every
additional mount. A plugin mount can reference `/Engine/` and the content roots
of its required dependency closure, including transitive dependencies through
content-free plugins; it cannot reference arbitrary sibling plugins or `/Game/`.
Catalog discovery and direct package loading use those same mount definitions.

`Shaders` names the actual Slang source directory, without an implicit suffix.
ShaderBuild registers `/Plugins/<Id>/` before its initialization freeze. The
existing mounted-source resolver, source/dependency hashes and reload generation
control compiler/cache invalidation. Mount-specific derived outputs live under
the host's DerivedDataCache, never the plugin source directory. Game consumes
cooked Shader data. Plugin programs join the same project Shader library during Cook.

`Configs` names a directory containing optional `Project.yaml`, `DurinEditor.yaml`
and `DurinGame.yaml` defaults. Project settings readers merge Engine's
`Configs/Project.yaml`, enabled plugin Project.yaml files in resolved dependency
order, then the project's Configs/Project.yaml. `LoadProjectConfig` only applies
those defaults to the active project's settings path; unrelated standalone stores
retain their own inputs. Module application settings merge the deployed immutable
`Templates/TP_<RuntimeVariant>.yaml`, ordered plugin `<RuntimeVariant>.yaml`
files, the project's matching config, and the existing saved user application
config last. Launch publishes the merged application configuration once after
admission and before logger initialization. Logging and module consumers share
the same settings. Existing command-line policies remain with their consumers.

`LoadConfigLayers` merges maps recursively; a later scalar or sequence replaces
the earlier value. Empty scalars/sequences are explicit overrides. Missing files
are optional; malformed YAML or I/O failure preserves the previous output and
reports the source file. No merge writes defaults into authored project files.
Game/default-Level and AssetManager readers consume effective project settings;
editing/saving continues to operate on the raw project file, preserving unrelated
fields and preventing inherited defaults from being materialized on disk.

Unavailable plugin types fail package loading before publication, with an
enable/restart/provider diagnostic. Serialized plugin dependency mounts are
checked before removed-field filtering, so unresolved plugin references cannot
be silently discarded as ordinary schema evolution. Failed loads retain source
bytes and publish no resident package; ordinary saves enforce read-only mounts.

## Cooked Game Deployment

`DurinAssetTool cook` resolves the effective Game selection for its target before
discovery and requires the admitted tool host to own the same plugin closure.
The explicit Game receipt fixes target configuration/build independently of the
host. A configuration-independent CookCompatibility source contract, native ABI
and existing family schema/version checks admit compatible host providers; target
Game DLLs are never loaded into the host. Host build/configuration remain external
evidence, while the runtime snapshot binds GameBuild and TargetReceiptSha256.
The full version 1 `ExportEvidence.json` captures that selection, mount permissions,
project descriptor, startup configuration, target/ABI identity, Engine Game template
and merged Project/Game defaults. The same Cook transaction also commits reduced
version 2 `RuntimeCook.json`, containing runtime identity, minimal selection, mount
permissions and configuration hashes. Both use existing auxiliary outputs bound by
`CookManifest.bin`; asset entries remain solely in that manifest. Delivery excludes
full evidence and its manifest record while retaining all asset records unchanged.
Full evidence remains outside the runnable tree; see
[Game deployment](../Runtime/Application/GameDeployment.md#delivery-layout-and-writable-storage).
The available native build inventory stays a superset of the selected closure.

Plugins use ordinary Cook reachability and AssetManager policy. Enabling a plugin
does not retain its whole Content directory. Explicit-load assets need Primary
Asset/AlwaysCook or bundle declarations. Native runtime Shader programs must
register through RenderCore's existing request inventory in Providers; Cook
publishes them in the project `Shaders/ShaderLibrary.dslb`, including programs
with no material references. Game runs Providers after object/asset-domain setup
and before the first rendering consumer freezes that inventory.

The engine GameExport service, hosted by DurinExportTool and dispatched by
DevTool `stage`, requires an explicit Cook generation and compatible existing
Game build. It checks frozen selection/descriptor inputs and target identity,
then copies retained Cook outputs, effective runtime configuration, ordinary
project roots and the selected Runtime/native dependency closure into a temporary
complete Game. Win64 ordinary and delay-load PE imports are inspected transitively;
only deployed files and Windows system libraries satisfy imports. Source PATH
searches, Editor binaries, developer Saved settings and authored shaders are
excluded. Selection-only changes reuse compatible builds but require a fresh Cook.

The version 2 `Runtime.json` uses deployment-relative paths and records
target/build identity, ordered Runtime modules, dependencies, mount bindings,
required configuration and hashes of the required native/configuration/Cook
inventory files. Core initializes generic startup paths before cached consumers;
Projects admits a detached project view without a deployed `.dproject` or workspace.
Startup validates these before publishing admission, checks
selection/configuration/mount bindings against the Cook snapshot, and preserves
the per-user LocalAppData override policy. It scans no source `.dplugin`
descriptors and needs no workspace, compiler or development Shader cache.

Stage exclusively creates a fresh runtime directory and writes ExportComplete.json
last after validation. Existing directories are rejected; failed/cancelled work
remains unmarked and retry uses a new path. There is no replacement or rollback.
Neither staging nor startup implicitly builds or cooks. The current native staging
implementation accepts Win64 x64 and macOS arm64.

## Editor Plugin Management

Open **Edit > Plugins** to review plugin names and next-start checkboxes. Search
matches the display name or stable plugin ID. A changed running-versus-pending
state is marked **Enabled after restart** or **Disabled after restart**. Hover
a name for its ID/version, running state and compatibility/build diagnostics.
Long names and dependency warnings wrap within each row. The list shows plugin
and requested-selection counts, distinguishes an empty catalog from no search
matches, and leaves fixed space below it for status and Save/Cancel/Restart.

Changes stay local until **Save**. Checkboxes record requests independently of
effective enablement: a checked plugin with an unchecked required dependency
stays checked and displays **Inactive: requires ...**. It can be saved and remains
inactive after restart until that dependency is enabled. Disabling a prerequisite
leaves consumer checkboxes unchanged. Checkbox actions never toggle other plugins.
Opening materializes the initial effective defaults as independent checkbox
values without dirtying or writing the descriptor or startup configuration; the next save persists those
values so unchecking a consumer cannot prune another checked plugin.
**Cancel** restores the last saved checkbox snapshot using cached metadata;
it neither scans nor reads or writes project/plugin files. **Refresh**, beside
Search, rescans plugin directories and reloads descriptor/build state from disk,
discarding unsaved checkbox edits as its tooltip explains. Closing and reopening
also reloads from disk. Failed refreshes retain the previous usable session and
display the error. There are no cascade controls or review modals.

Saving validates the next-start dependency/resource/mount closure and uses the
existing project-edit lease and atomic startup-file replacement. It rejects a
project descriptor or startup file changed since the window loaded, pending project edits,
read-only files and ownership conflicts without partially replacing the file.
Only `Configs/Plugins.json` changes; active modules, mounts, Shader roots and effective
configuration retain their startup snapshot. A missing or incompatible build
does not prevent saving or restarting a valid selection. The window warns that
unavailable plugins will be skipped; build them explicitly to activate them. No
management action builds binaries or republishes an inventory.

Saved selections differing from the running selection display a restart-required state.
**Restart editor...** rechecks the saved project/startup files and selection,
then uses the normal all-document exit workflow. Pending document operations
and failed saves retain the editor; Cancel leaves documents open and plugin
settings saved for a later restart. Relaunch is deferred until shutdown and
preserves the explicit project path. Changes covered by an existing compatible
inventory require no rebuild. Build and restart remain separate user actions.

`FPluginEditSession` owns the value-only draft and cached metadata/diagnostics.
Checkbox changes only evaluate the in-memory graph; they do not read files,
hash descriptors, resolve the workspace or admit binaries. Opening/refreshing
captures metadata and build availability; save and restart revalidate disk state
through the shared startup services. The project manager owns startup-file persistence and
`MainFrame` owns presentation and restart routing.

### Editor Startup Failures

Interactive Editor admission validates optional plugin closures independently.
Missing descriptors, incompatible or absent native artifacts, and invalid resource
roots skip the affected request and dependent requests while unrelated usable
plugins remain eligible. Invalid startup configuration or catalog-wide metadata
failure retains the Editor with diagnostics. Saved requests are never rewritten
on startup failure. Strict resolution/admission remains available to tools and tests.

Module factory/startup failures skip the remaining modules of that plugin and its
dependent plugins. Already loaded native code remains resident through shutdown;
published resource roots are not removed live. If a project-required provider is
unavailable, project root modules/content initialization are withheld while the
Editor and Plugins window remain available for diagnosis. Startup logs and Editor
notifications report failed plugins. Cook and staged Game admission remain strict.

## Validation

Python and native tests consume shared read-only Cases.json in
`Engine/Tests/Native/PluginResolutionTests/Data`, comparing golden canonical
success manifests and expected error/chain fragments. Python also checks schema
constraints, existing Engine and Sandbox roots, descriptor-reader parity,
relocation, and fingerprint invalidation. CoreFileSystemTests covers active-project
override capture and invalid input rejection. Follow the
[testing workflow](../Agents/Testing.md) for execution.

Projects.json additionally supplies common ordinary-project fixtures for native
and Python readers. Native coverage checks query/admission failure isolation,
mount-storage identity, pending-versus-active edits, atomic save failure, and
case-insensitive override removal. Process coverage verifies Browser/explicit
project admission, history protection, edit-session exclusion, and relaunch
request consumption. Native platform qualification is recorded in the plan.

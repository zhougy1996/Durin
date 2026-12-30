# Asset Cooking and Publication

Summary: Define offline Cook inputs, dependency reuse, typed failures, and transactional output publication.

Last reviewed: 2026-12-30

## Coordinator and input ownership

Target interpretation and immutable operation capabilities follow
[target platform build policy](TargetPlatforms.md). Each run owns a copy of its
request before callbacks. Each asset family declares its native recipe inputs.

Engine package capture prepares material shader maps, texture and StaticMesh render/collision
products before export serialization. Each asset owns `FCookedPlatformData`
keyed by target platform, including pending work, input stamps and detached bulk.
Serializers borrow completed products directly from the asset; there is no TLS
product table. Direct Engine package serialization uses the same preparation
entrypoint. Cancellation/failure drains work and clears the acquired entries
before returning without publication.

`FCookContext::AddPackage` accepts a self-contained package image or a live
package. Live serialization binds external `FBulkData` ranges to the DAST
summary. Asset classes
own their Cook lifecycle overrides. `FCookContext::AddPackage` and direct package saves use
one common package capture; object hooks cannot publish plans. There is no Cook
contributor registry, registration scope, handle, or registration snapshot.

The standalone host loads types and providers before package work, joins their
operations, releases objects/resources, then unloads native code. Class hooks have
the same lifetime as their reflected type; operation callbacks do not extend a
module's lifetime independently.

CMNF entries are sorted by normalized cook-relative path and record kind, required
flag, byte extent, and XXH3-128 digest. Raw companions use `PackageBulk`;
package-only output has no companion entry.

Win64/Game and MacOS/Game Cook with retained runtime packages also supply `Shaders/ShaderLibrary.dslb` as a
`ShaderLibrary` auxiliary output. It is detached before the store transaction,
validated by its producer, staged and committed with package outputs, and
recorded in CMNF. Failure at its stage or commit participates in the same
reverse-order rollback; it is never published beside the Cook transaction.

Tool-hosted Game Cook also captures the effective Game plugin selection, target,
mount permissions and runtime defaults before discovery. Its detached
full `Metadata/ExportEvidence.json` and reduced `Content/RuntimeCook.json` are PluginSnapshot CMNF
auxiliary outputs in that same transaction. Plugin assets follow ordinary retained references and Primary Asset
policy; there is no additional plugin root list. Native plugin programs join the
existing runtime Shader inventory and project library, even without retained
material assets. The tool publishes this library even for an empty asset set.
Cook preflight registry failures preserve the JSON report contract and include
registry errors and checked-but-blocked plugin dependency reasons.
The [deployment contract](../../../Workspace/Plugins.md#cooked-game-deployment)
owns native/configuration staging and detached startup admission.

Tool-hosted Game Cook resolves a project, platform, architecture, target
configuration and compiler ABI through Projects. Before discovery the host
checks its Game plugin closure and captures mounts and effective configuration.
A configuration alone is sufficient. An explicit completed receipt supplies the
target and adds launcher and engine version checks. Both paths publish the same
v2 evidence and v3 runtime projection without binding a native product.
A Debug Editor can Cook for Release Game without loading Game DLLs.
Package, shader and asset readers own their format and version checks.
See [Cook target binding](../../Application/GameDeployment.md#cook-target-binding)
for the resulting deployment constraints.

A Cook with a Game target includes `/Engine/Materials/DefaultMaterial` as
a startup root. World initialization requires the default surface even when
the selected level has no serialized reference to it.

Engine collects the two optional game roots from the admitted project settings.
The settings reader can capture scalars before mounts exist. After mount setup,
runtime and Cook share the exact top-level path parser for `Game.DefaultData`.
Cook checks the resolved registry export against DPrimaryDataAsset without
loading the object for root selection. `Game.DefaultLevel` names a package
that must resolve to one top-level DWorld. Validate each key before deduplicating
final package paths and keep the setting name as the explanation origin.
Missing objects, wrong types, ambiguous worlds and required-root conflicts with
NeverCook fail before publication. Ordinary references retain dependencies.

Cook reads admitted project settings.
Changes to editor files require a configuration reload to affect project roots.
`Editor.StartupMap` does not select a game root. See [project settings](../../../Workspace/WorkspaceProjects.md#project-game-settings).

Sandbox declares /Game/Gameplay/PlayerPawnDefaults.PlayerPawnDefaults in that entry.
Its DPlayerPawnDefaults.Mesh is a serialized hard reference to GrayboxPawn; PlayerPawn
loads this same typed defaults asset at BeginPlay and applies Mesh to its visual
component. The project asset is the sole mesh identity. There is no separate pawn
Cook root, custom Sandbox AssetManager or CDO-wide dependency scan.

ShaderBuild accepts `FShaderCompileOptions::SourceArtifacts` for a fixed input
session. `FShaderSourceArtifacts` copies caller buffers and exposes only const
access. Dependency discovery and compilation use its lexical file identities;
missing imports/includes cannot fall back to disk. These service requests bypass
live metadata and shader caches. Sessions reject noncanonical paths, names over
4096 bytes, more than 65536 files, files over 64 MiB, or total source bytes over
512 MiB. Ordinary shader requests retain the mounted-source/cache route. Cook
hashes mounted source identities and search roots once during dependency discovery,
then compiles the detached runtime library from the stable
files through ordinary provider invocations. It does not retain a whole-run source
copy or pin an invocation across the run. The standalone host keeps provider code
loaded through work completion and object/resource shutdown. Explicit fixed-input
service requests retain their no-fallback behavior.

Cook resolves explicit, project and manager-selected roots before traversal.
Cook remaps package dependencies and imports in the output linker tables. Redirectors are
omitted from game output. The editor repairs authored packages separately
through ordinary saves. Missing targets,
cycles, type mismatches, corrupt aliases, duplicate output identities, or
incomplete reference projections fail before manifest publication.

Production Cook runs once in `DurinAssetTool cook`, then exits. The invoking
workflow saves edits and finishes imports first, and keeps all participating
packages, companions, external files, shaders, configuration and native code
stable until exit. Unsaved editor memory is excluded by the process boundary.
Concurrent edits are unsupported: discard the output and rerun. Cook neither
prevents nor guarantees diagnostics for such edits.

The host rejects overlapping output destinations after resolving existing
filesystem aliases. DDC, shader intermediates and logs use separate writable
locations; see the [tool workflow](../../../Development/Tooling/DurinDevTool.md).
Cook never saves or repairs authored inputs. Shutdown joins compilation and tasks,
releases assets/resources, then releases the Renderer inventory library.

The coordinator sorts and deduplicates roots after manager policy runs.
FCookDependencyDiscovery::Acquire reads exact references from stable package
files and applies retention policy. Discovery failures retain their typed cause.
After selection, references through reflected top-level `EditorOnly`
fields remain validated build inputs but do not add runtime packages when those
fields are stripped. Unknown custom archive fields retain runtime dependencies.

## Primary asset policy and cooked discovery

The coordinator reads `GetAssetManagerSettings()` and constructs the
configured native DAssetManager after reflection and authored catalog admission.
It invokes `ModifyCook` once before dependency discovery and
`ModifyCookReferences` for each retained runtime package. The latter adds the
bundle paths declared by primary assets in that package, as in UE's
[ModifyCookReferences](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/UAssetManager/ModifyCookReferences).
These management edges are not serialized hard/soft reference edges and do not
make ordinary runtime loads recursively expand soft references.

`AssetManager.DirectoriesToAlwaysCook` in `Project.yaml` accepts mounted
package directories. `ModifyCook` adds every registered package below each
directory as a root, including packages without a primary asset ID. The
directory boundary excludes sibling names that merely share a prefix.
The setting applies to every Cook using that project configuration.
A conflicting NeverCook rule fails the Cook like any other required root.

Rules use the same project defaults, non-default type fields and explicit per-ID
overrides as [Primary Asset Management](../Packages/PrimaryAssetManagement.md).
Representative content qualification must add non-default examples as explicit
Cook roots. A successful default-Level startup proves only its retained closure;
test runtime-selected assets through explicit roots and their Shader/texture dependencies. Use a
source-free Game delivery without ShaderBuild or authored Shader sources in
addition to an Editor Cook round-trip. Never broaden a project's plugin selection
to qualify optional plugin content; use an isolated opt-in fixture instead.

Unknown defers to ordinary Cook discovery; AlwaysCook adds managed packages;
NeverCook excludes optional soft and bundle references. Cook fails before publication if NeverCook excludes a required root from
the request, project settings or manager, or a retained hard dependency. Build-only inputs remain valid inputs
without becoming runtime packages. No required hard dependency is silently cut.

Direct management covers a primary's package and its declared bundle packages.
With ApplyRecursively, a visited traversal extends management over hard package
dependencies and declared bundle edges. A higher-priority primary stops a lower
manager from inheriting its secondary closure. Among managers for each package,
highest-priority non-default rules at the selected management priority determine
inclusion. Incompatible rules at that priority report the package and both
primary IDs deterministically and fail before publication. UE's
[CalculateCookRuleUnion](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/UAssetManager/CalculateCookRuleUnion)
selects NeverCook and reports equal-priority conflicts; Durin's fatal publication
boundary is intentionally stricter. This is a documented subset, not licensed
UE source equivalence. EditorOnly types ignore AlwaysCook but retain NeverCook
policy, following [FPrimaryAssetTypeInfo](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FPrimaryAssetTypeInfo).

Only Unknown, NeverCook and AlwaysCook are supported. Other enum/settings values,
any ChunkId other than -1, and enabled AcquireMissingChunksOnLoad (also the UE
spelling bShouldAcquireMissingChunksOnLoad) fail explicitly. Disabled installation
retains the default behavior. No physical chunks, installer,
or distribution-specific Cook modes are provided.

`FCookCoordinator` uses `BuildCookedRegistryIndex` to
write the DAST front matter of every retained package, including generated
cells and incremental hits, to `Content/CookedRegistry.bin`. Even an empty Cook
requires an index with zero rows. Only CookManifest v4 is accepted. Recook
older output into a clean directory because a rejected manifest cannot establish
ownership of stale files. Rows follow the manifest's
relative package path order and carry the main file digest. Each v4 record contains an 8-bit kind, a 16-bit UTF-8 path length, a 64-bit
file size, the two 64-bit halves of the XXH128 digest and the path bytes.
Records have no flags. The manifest binds the index by kind, path, size and digest. Publication stages the
index with the other auxiliary files and commits the manifest last.

Game bootstrap verifies the index and decodes its front matter with the DAST
registry reader, publishing primary IDs, bundle metadata, references and
fingerprints together before reflected default construction. Missing or corrupt
index data fails bootstrap before publication. The loader checks package bytes
against the committed digest when loading from storage. External bulk retains
its generation check at resource registration. Cook emits DAST v19 packages. Cook capture skips generic Registry tags.
Validate the projected top-level
classes against the summary before publication. Unresolved classes fail Cook.
Authored maps use `.dmap`. [World Partition](../../World/LevelSystem.md#hierarchical-grid-placement)
binds each cell's soft World path before parent capture and marks its
generated `.dasset` package `CookGenerated` before registration. Preserve that
flag in the summary and registry, and the extension in the save plan on reuse.
Current byte inputs with editor tags require re-encoding, even
without redirects or relocation. Reuse requires the current summary version and matching digests.
Primary IDs, bundles and dependencies remain available at runtime.
See [runtime bootstrap](../Packages/AssetPackages.md#runtime-bootstrap).

The following historical measurements include the retired RoadWeaver project.
The Win64 Release Game measurement times catalog initialization after
configuration. Each project used 30 fresh processes reading new copies written
with unbuffered, write-through I/O on a Samsung 870 EVO SSD. Projects alternated
order. P95 uses nearest rank. File opens were traced in separate, untimed runs.

| Project | Packages | Index bytes | Content opens, loose → indexed | Cold P50, ms | Cold P95, ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Sandbox | 12 | 18,798 | 15 → 4 | 11.30 → 1.57 | 16.69 → 2.16 |
| RoadWeaver | 36 | 96,647 | 39 → 4 | 32.65 → 2.38 | 49.58 → 3.15 |

Both indexed runs opened the manifest, index and two Cook plugin snapshots.
Including metadata probes, native file-open attempts fell from 191 to 4 for
Sandbox and from 755 to 4 for RoadWeaver. The comparisons use source Cook
output directories containing both plugin snapshots.

**Exported Game startup.** At revision `c10c4ce6d`, both projects were
exported twice with the Win64 Release exporter. The v1 control used loose
header discovery and the pre-index load behavior. Both deliveries used identical
native binaries, config, shaders and package payloads. Each timed launch ran
until the configured default map committed and its scene generation presented
a frame. A temporary timer captured that event before writing the trace.

| Stage, median | Sandbox v1 | Sandbox v2 | RoadWeaver v1 | RoadWeaver v2 |
| --- | ---: | ---: | ---: | ---: |
| Process launch to default level presented, s | 2.132 | 2.063 | 1.889 | 1.796 |
| Registry initialization, ms | 16.66 | 1.45 | 62.80 | 2.61 |
| Main package file reads, ms | 1.65 | 5.39 | 0.83 | 1.92 |
| Manifest digest check on main bytes, ms | 0 | 0.049 | 0 | 0.025 |
| External bulk read and validation, ms | 21.16 | 21.21 | 7.33 | 7.36 |

Each project had 16 paired launches at fixed installation paths, alternating
project and version order after one warm-up per delivery. Native binaries and
driver caches could stay warm. Each launch used fresh unbuffered, write-through
copies of the manifest, runtime snapshot, index (v2), main packages and bulk
files. The GPU was a GTX 1060 6 GB. Registry time starts after configuration.
File-read times cover both synchronous and async reads. First-load I/O counts
the union of read, digest and bulk-validation intervals before scene readiness.

Sandbox presented `/Game/Levels/GrayboxStage15` after reading 11 of 12 packages
and validating four bulk files (5,847,514 bytes). RoadWeaver presented
`/Game/Levels/L_RoadWalk` after reading three of 36 packages and validating one
bulk file (2,099,120 bytes). Counts and bytes matched between versions in every
pair. The median paired registry savings were 15.52 and 58.90 ms respectively.
First-load I/O increased by 2.56 and 0.93 ms on the same paired statistic,
about 16% and 2% of those savings. The median paired increase for main reads
and their new digest check alone was 3.86 and 1.14 ms. Bulk validation already
ran on load in v1. Whole-game readiness varied in both directions: v2 presented
sooner in 10 of 16 Sandbox pairs and 11 of 16 RoadWeaver pairs.

Cook reference discovery uses ordinary authored loading's generic removed-field
rule. A serialized field missing from its known declaring class is skipped;
its removed-only hard dependencies do not become Cook roots or required build
packages. A target also referenced by a surviving field remains required.
Header-only dependencies are retained, and current-field type mismatch,
unknown classes and invalid wire data still fail. There is no historical field
name list or special AuthoredComponents adapter. Cook saves current fields
without rewriting the authored inputs.

## Object lifecycle and selection

`DObject` exposes `BeginCacheForCookedPlatformData`,
`IsCachedCookedPlatformDataLoaded` and `ClearCachedCookedPlatformData` with a
`const ITargetPlatform*`, following UE's target-keyed lifecycle. The object owns
each pending cache entry; polling does not depend on an active serialization
scope. `NeedsLoadForTargetPlatform` receives the same platform pointer for
selection and package capture. `PreSave` derives cooking state from that pointer.
`FObjectCookContext` carries dependency-event target/request
values, declarations and typed results without depending on Engine or its build
providers. Required named request values become captured dependencies. Native
`AppendToClassSchema` hooks bind through `FClassParams` and intrinsic construction;
`DClass::AppendCookSchema` visits distinct hooks root-to-leaf without CDO access.
Static schema hooks do not call their parent; object virtual overrides do.
Family hooks write declarations directly into this context.
Class schema collection clears the package identity and accepts only shared
configuration/producer-version values. Declare package and external-file inputs
in `OnCookEvent`, where the instance and package are available. This prevents a
once-per-class cache from reusing declarations chosen for the first package.

Asset Begin creates its own queued target entry, independently of package capture.
Repeated Begin reuses an entry while its inputs remain current. Reuse and capture
check family input guards and package identity; texture source/settings
invalidation advances a private authored-build revision even without package edits.
First polling admits queued work before snapshot capture; the package scheduler configures the
request before that first poll. `FPackageCookPreparation::Poll` returns Success,
Error or Incomplete and never waits for budget or task completion. An unavailable
reservation leaves work queued while other entries progress. Mesh captures
immutable source/settings and physics-input tasks;
worker work builds/encodes detached products without reading Mesh or BodySetup.
Texture preparation builds a detached product for the requested target; it never installs or serializes the running preview. Small/cooked-only paths and
explicit synchronous adapters remain supported. Without a running task scheduler,
detached adapters execute synchronously; ordinary load-time compilation retains its
existing policy.

`SerializeAssetPackageBytes` and `SerializeAssetPackageClosure` perform authored
encoding only. `FAssetPackageSerializationOptions` contains encoding rules: save
mode, editor-only retention, value overrides and field filtering. It has no Cook
target, input reader, scheduler or preparation-result channel.

The Cook owner polls selected objects to completion. Family serializers read
asset-owned products during linker capture. The synchronous capture boundary
waits between polls. The scheduler itself never waits. Ordinary capture never
starts platform-data work. Cook checks prepared inputs again after capture.
Each preparation report contains scheduling metrics and material shader code.

`FCookPackagePreparationOptions` defaults to four outstanding preparation
reservations, 512 MiB of working reservations, and a separate 1 GiB retained-product
limit. Reserve before capturing inputs; completed operations release reservations
so later polls can admit queued work under smaller budgets. Mesh uses checked geometry and physics envelopes.
Oversized work fails explicitly. Owner-thread report metrics record
reservation peaks and retained product bytes, not physical allocator measurements.
Scheduling limits do not enter recipe or output identities.

Completion is distinct from success and from request termination. Common teardown
cancels all outstanding work, joins owned tasks/requests and clears every started
object, including failed, canceled and nested captures. Worker callbacks never need
a game-thread pump to finish. Request cancellation is polled on the owner thread
and latched into lightweight provider tokens and CPU producer loops. Accepted DDC
work may finish normally; its result is not installed for a canceled asset.
Polling returns false while work is pending and true after either success or
failure; the separate result carries failure or cancellation. Clear cancels and
drains pending work before removing the cache entry. `ClearAllCachedCookedPlatformData`
signals every entry before draining any, and object destruction invokes it.
`WillNeverCacheCookedPlatformDataAgain` releases retained entries as a lifecycle hint.
Draining uses native task/request waits and has no hard timeout. Each detached
operation owns a lightweight CPU cancellation token and its DDC request owner.
Cancel signals the token; family adapters, including mesh collision preparation,
borrow the owner until their DDC requests have drained. Package Poll remains
Incomplete during canceled-work retirement and starts no further queued work.
Token callbacks and observer registrations are not involved.
Cross-package overlap and simultaneous targets on one object are unsupported.

Package capture routes `PreSave` before platform preparation. Eligible
objects created by the hooks join the preparation list and can contribute
reachable exports. They receive no additional PreSave in that capture.
Cancellation during preparation drains started work and prevents publication.
See [capture lifetime](../../ObjectSystem/PackagePersistence.md#operation-lifetime-and-completion)
for the identity and graph mutation rules.

Hooks must preserve accepted live programs and build inputs. Mesh source,
metadata and render revisions are checked before product consumption and
after capture. Direct untracked native writes remain unsupported. Heavy
construction and DDC work stay outside serialization and PreSave.
Detached products are bounded to one capture and exact target/revision.

`IsEditorOnly` and `NeedsLoadForTargetPlatform` determine Cook exclusion, including
excluded ancestors. Material functions are editor-only but remain build inputs.
A kept hard reference to a valid policy-stripped object serializes null, within
or across packages, without modifying the live pointer or retaining a dangling
import. Invalid/missing/wrong-type references and explicit save omissions retain
their own validation. Soft paths preserve authored identity but do not promote a
stripped target into runtime output. Retaining diagnostic editor fields cannot
resurrect an excluded object. A package with no runtime exports is `omitted`, even
when explicitly requested; mixed packages retain their eligible exports.

Authored saves invoke the dependency event with `bCooking == false`, persisting
package build edges separately from hard/soft runtime references in Registry v4.
Other declaration kinds are Cook-only. Metadata aids scheduling; current Cook
object declarations own direct/transitive semantics, and metadata-only build
inputs observe source/bulk directly. Earlier Registry versions are rejected. See
[package persistence](../../ObjectSystem/PackagePersistence.md) and
[package format](../Packages/AssetPackages.md#defaults-and-version-policy).

## Dependency discovery and reuse

`FCookCoordinator` requires the object owner thread and rejects nested runs before
callbacks. It is an internal orchestration component, with no live-editor or
concurrent-session guarantee. `FCookDependencyDiscovery` retains dependency metadata,
content hashes and small declared values. It does not own an isolated object graph
or retain whole-run package/bulk copies. Ordinary loading provides recursion,
aliases, cycles, residency and file-backed lazy bulk. Existing residents in this
process are valid; ordinary non-Cook load/mutation admission remains unchanged.

Discovery verifies the saved hash of each main file and streams external bulk
and declared files through a bounded hashing buffer. It uses Registry class and
version metadata only when the saved hash matches the current file. A mismatch
forces fresh header and Linker decoding even if file size and timestamp match.
On a projection miss, discovery reads validated Linker tables and extracts reference routes directly
from Property Tags. It tracks imports in removed fields, including nested
fields, and drops a hard dependency only when no surviving hard reference
uses that package. Header-only dependencies remain. Export paths retain
Linker order so each one-based source object ID identifies its platform
exclusion record. Discovery releases decoded values and source buffers before
evaluating the load-dependent projection. Bundle explanations use the same
Registry snapshot as discovery.
Object capture detaches linker tables and bulk payloads while prepared products
are available. The source package can then be unloaded. Each package keeps its
own logical identity throughout Cook. Generated cells receive their final paths
at creation. Once all generated exports are known, `TakeSavePlans` resolves
tagged references and redirects, validates the asset metadata and encodes each
linker once. Writer errors surface during finalization.

Object overrides prepare derived state without saving authored files. The common
publisher captures each retained package once. `FScopedOfflinePreparation` selects
ordinary synchronous load-time preparation and suppresses StaticMesh editor
compilation during offline loading. Explicit detached Cook preparation can run
asynchronously within that scope. Ordinary mutation/loading admission is unchanged.

Each exported class contributes a reflected schema digest (XXH128) and a native
declaration digest computed once per run. The projection uses both digests. The
build graph uses the reflected digest and individual native declarations. Object
`OnCookEvent(PlatformCookDependencies)` declarations and eligibility are evaluated
on a projection miss. Only reusable projections are persisted. Projection
`bCanReuseWithoutLoading` is independent of current dependency completeness and
output fingerprint comparison. Arbitrary instance-computed configuration/schema
values require loading and reevaluation each run; unchanged complete values can
still hit outputs without preparing or recapturing. Hooks with genuinely untracked
inputs set `bDependenciesComplete = false`; incompleteness propagates through
transitive build edges, while direct edges observe only source/bulk. Empty default
hooks follow the complete-declaration contract and need no family registration.

An included object whose cooked serializer introduces hard references
can report their live targets in `FObjectCookContext::RuntimeReferences`
during dependency discovery. The hook runs on the source instance. These
edges follow the normal target, redirect, selection and transitive build
rules. Discovery reevaluates such instances on subsequent runs because
other packages may change their emitted references. The cooked output
remains eligible for reuse. Class hooks cannot emit per-instance targets.

Declarations use stable logical names and these semantics:

- Source package and owned bulk identities are automatic. Hard package references
  are transitive build inputs. Soft references determine runtime reachability.
  For soft redirects, the owner also observes the alias and final package path
  because the linker rewrites that path. Target content alone does not invalidate
  the owner through a soft edge.
- A direct package input observes its source and bulk, including redirect aliases
  and final target. A transitive input also visits its declared build inputs.
  Cycles terminate once per node. Build-only packages do not become runtime roots.
- Discovery hashes external files on every run. A reusable projection keeps the
  file locator for reevaluation. Only its logical name and digest enter the build
  inputs. Configuration and producer declarations provide canonical bytes.
- Each hook must declare a key only once. Matching declarations from different
  hooks share one package entry. Conflicting declarations fail discovery.
- Names, kinds, lengths, and values are canonically framed. Family behavior
  versions, relevant reflected schema, target/profile, and editor retention are
  included. Process revisions, timestamps, absolute paths, scheduling, and DDC
  location are excluded. Native constructor defaults, custom serializers, build
  algorithms, and other unreflected behavior require an explicit class-schema or
  producer version bump; callback output is not automatically a complete recipe.

Built-in Texture2D, TextureCube, VolumeTexture, and StaticMesh declarations include
native builder versions. Sky Light references are normal TextureCube package
dependencies; filtered lighting is transient GPU state, with no external IBL
payload. StaticMesh pending authored mutation remains an invalid offline input.

Class-owned `VersionCoveredClasses` explicitly qualifies exact class names after
an audit of inherited/nested native behavior. New subclasses do not inherit that
qualification implicitly. `UsedCustomVersions` identifies current local definitions,
including policy and Cook-only paths before projection reuse. Source-recorded GUIDs
also contribute their current local versions. Missing definitions fail discovery.
Class hooks declare an explicit producer version for behavior that depends on
types constructed only during Cook.

Qualified packages hash only used custom versions and class-declared governing
configuration inputs. Unknown/incomplete class coverage retains all registered
versions and conservative request settings. Built-in texture leaves and StaticMesh declare audited coverage. Build-only classes remain dependencies after
runtime stripping. Automatic hard imports remain transitive; explicit declarations
retain their direct/transitive semantics. Native behavior changes still require
an appropriate schema/version bump.

`Metadata/CookState.bin` version 9 binds the entire incremental cache to the XXH128
digest of the exact published `CookManifest.bin` bytes. A mismatched pair
invalidates both package hits and input projections, including after an interrupted
publication. A trailing XXH128 checksum protects the state including its dependency projections. The state retains input fingerprints, serializer identity, build
dependencies, referenced material stage code hashes and a separate input projection
table for selected, omitted and build-only packages. Package hits contribute their referenced
code from the previous shader library. Missing code requires fresh capture. Projections bind source, bulk and current
reflected/native/version/schema inputs to ordered exports, eligibility, explicit build
packages, unresolved reference routes and instance declarations.
On a hit, discovery skips Linker decoding and reference extraction. It replays
the routes against current redirects, target exclusions, NeverCook rules and
asset manager policy. `reusedSourceProjections` counts these hits independently
of output reuse. External
file descriptors keep locators separate from content identities. Class schemas are
recomputed each run. Earlier, invalid, duplicate, truncated or incompatible state
becomes a safe miss without legacy migration readers. Cook never repairs or resaves
authored inputs; authored package compatibility remains independent of CookState.

The manifest records published file sizes, digests and extensions.
Map serializer version 10 invalidates cached parent maps with the old streaming
graph, including ordinary maps. Other packages and generated cell payloads
use version 9. Partition Cook evaluates each cell independently. Its fingerprint
uses the generated path, ordered actor GUIDs and serialized cell content and
bulk in place of the parent source bytes. Target, schema and external dependencies
still apply, so editing one cell can leave other payloads reusable.

Each ordinary package and generated cell computes its own dependency fingerprint
once and uses it for the reuse decision and any fresh state entry. Reuse requires exactly one main file for the virtual path
(`.dasset` or `.dmap`). The coordinator verifies the main and optional bulk files
by streaming them and checks the package summary against the manifest.
Missing or corrupt output at discovery triggers recapture. Missing or invalid
prior manifests also force recapture.

Each `FCookSavePlan` has one source. A `FCookCapturedPackage` owns package and bulk
buffers and supplies their sizes directly. Its shader code transfers to the
shader library during capture. A `FCookPublishedReference` carries verified file
sizes and retains only the DAST front matter needed to build the registry index.
The index builder releases each referenced header after writing its row. The store
rechecks referenced files against the manifest under its writer lock. A changed
reference fails publication. Only captured packages can repair corrupt files.

Hits, fresh captures and dry
runs share dependency evaluation; retained runtime packages also produce the
auxiliary shader library. Package reports distinguish Cook hits, captures and omissions;
DDC hits and rebuilds belong to build operations. Failure and cancellation are run outcomes. All-omitted runs publish valid empty package manifests/state without
an unnecessary shader library.

Discovery limits are 65536 packages and graph/runtime edges, 256 MiB per read file, and
1 GiB of accounted retained input data. Dependency sets use at most 65536 records,
1 MiB per value, and 64 MiB encoded data; the prepared graph shares source hashes
across expansions. Cook state is bounded to 256 MiB and retained detached output bytes
to 1 GiB; metadata-only reuse references do not consume that output-byte budget.
These bound payload storage rather than total process RSS or native callback
allocations. The JSON `peakRetainedBytes` field accounts retained dependency values
and detached outputs; it excludes temporary codec/compiler buffers and ordinary
loader/resource allocations. Shader identity evaluation separately caps total source bytes at 512 MiB and checks
cancellation between directory entries, read chunks, and library requests.

## Results and failure ownership

`FObjectCookResult` separates generic typed failure/cancellation from completion.
Texture and mesh preparation share this result. Producer diagnostics
are returned by value rather than recovered from logs. Preparation has no
family-specific failure side channel or report-owned duplicate result.

Cook discovery retains its first `FCookInputFailure` in its own failure channel;
`FCookRunResult::InputDiagnostic` receives that owned record alongside the run
`FCookInputResult` status and diagnostic text. Package planning adapts preparation
errors once to its result; cancellation remains distinct. Dependency graphs adapt to Cook input
status without passing through asset read or write classifications. Cancellation, input write conflicts, file IO,
file/aggregate byte and package-count limits and unknown packages have typed
codes with owned identities and limits.
File failures retain the full IO operation, native error, path, offset and size.
Declaration validation uses distinct count, name, duplicate, package, external
file, value, retained-storage and reserved-kind errors. These own the declaring
package, kind/name, file and applicable byte/count bounds. Invalid package paths
retain their complete `FObjectPathError`; payload-shape rejection remains separate
from path parsing. Declaration failure prevents object preparation and output
publication, while an earlier retained cause remains valid across later runs.
Dependency discovery has no string-based failure entrypoint. Root counts and
classes, runtime edge limits, Bulk size/digest mismatch,
schema availability, schema depth/field/type/encoding limits and retained schema
or dependency storage all produce Cook-owned input failures. Schema failures retain
class/member identities and limits; Bulk failures retain expected and actual
sizes and digests. Reclassifying a missing reference as MissingDependency keeps
the underlying diagnostic text. Projection disposition and the first input
failure remain independent of diagnostic formatting.

The asset-result adapter formats explicitly and preserves the existing
classification; discovery retains its first failure and independent input status.
File reads publish bytes only after every chunk succeeds; failed reads leave the
output empty.

Codec and graph results own typed errors, record/package identities, indices,
limits, and nested causes. Their output rules are:

| Result | Failure and publication behavior |
| --- | --- |
| `FCookDependencyCodecResult` | Encoding/decoding clear outputs; fingerprinting returns the same result and clears its output. Canonical ordering and byte framing are preserved. |
| `FCookDependencyGraphResult` | Initialization clears prepared nodes; expansion clears output records. Retains conflicting dependencies, aggregate counts, and codec causes. |
| `FCookStateResult` | Clears byte/state outputs; publishes only a complete candidate. Dependency framing errors remain distinct from payload errors. |
| `FCookManifestResult` | Encoding clears bytes and checks sorted unique paths, entry validity and index presence directly. Decoding resets the manifest and verifies the checksum. |

Discovery formats graph/codec context at its error boundary while the result
is alive, preserving CorruptFile classification without a write outcome.
Cook-owned codec/state/publication statuses are not embedded in ordinary asset
diagnostics. The output store retains complete state and manifest causes.

`ResolveCookedPackagePath` and `ResolveCookedCompanionPath` return
`FCookedPathResult`, distinguishing root, virtual path, mount, normalization,
extension and containment failures. Results own their root and path context;
failed resolution clears the output path. Output-store validation retains the typed path cause.

`ValidateCookOutputRoot` returns `FCookOutputRootResult` and performs no writes.
Its error distinguishes absolute-path requirements, filesystem inspection and
canonicalization, authored-tree overlap, entry bounds, and alias escape. Results
own output/related/resolved paths, system error codes, and applicable counts.
The store retains the typed root cause; the coordinator and command host format
errors at their presentation boundaries.

`FCookContext` owns target settings and a private queue of pending packages.
Each entry holds linker tables and shader code. `AddPackage(DPackage*)`
checks the target, package and duplicate identity before capture. It returns
`FCookPlanResult` with the package path and diagnostic on capture failure.
Callers can query `GetPendingPackageCount()`. Only `TakeSavePlans` exposes
finalized plans. The context has no disk output root.
Family preparation returns `FObjectCookResult` with an owned diagnostic.
`FCookContext::AddPackage` adapts it once to the plan result. The coordinator
retains that error as `PreparationCause`; no contribution-result wrapper or
separate family failure channel exists. Starting another run clears the cause.
Metadata admission rejects explicit roots with no runtime exports and runtime
hard references to excluded source-only objects before any CookState reuse.
Source-only objects and their descendants are omitted from runtime exports;
their bytes, schema and transitive build inputs still invalidate consumers.
EditorOnly references are stripped normally; diagnostic retention writes null
for an excluded target without promoting that target into runtime output.
Live capture applies the same policy and validates hard references with field
and object diagnostics. CoreDObject accepts the generic filter without depending
on Engine asset classes.

Coordinator capture failures retain `FCookCaptureResult` in `CaptureCause`.
Finalization errors own the complete `FCookPlanError`, including the capture or
canonicalization diagnostic. Successful finalization with an unexpected plan count
retains actual and expected counts instead. Both carry package and serializer
identity. Failed capture never reaches output publication; later runs reset the
cause without invalidating copies retained by callers. Formatting remains at the
run presentation boundary.
`FCookRunResult::Error` uses `ECookRunError`; its boolean success depends only
on `None`. Run disposition remains in `Status`, while `bDryRun` records request
mode separately. The coordinator writes typed codes for every terminal path.
`CookRunCodeName` preserves command/JSON code names, including successful
`dry-run` versus `succeeded`; no string code remains in the run result. Per-package
results expose one JSON `status` field. The command uses
`CookPackageStatusName` and `FormatCookPackageResult` with the structured status,
while package identity, serializer, stage and byte counts remain independent.
`FCookRunResult` stores no
diagnostic text; `FormatCookRunError` formats codes, owned identities, counts and
nested causes at command and test presentation boundaries. Fingerprint failures
retain their codec cause; output-budget failures retain requested package/bulk
bytes, retained bytes and the maximum.

Run preflight retains complete output-root, project-settings and default-level
path failures in `OutputRootCause`, `SettingsCause` and `DefaultLevelCause`.
Shader library failures retain their owned `ShaderDiagnostic`; cancellation is
propagated independently without a failure cause. Diagnostics are reset with the
rest of the result at the start of each run. Project settings
still expose their existing typed-code/text result and Cook does not reconstruct or classify that text.

`TakeSavePlans` consumes pending packages and the generated export table together.
It computes digests from the final bytes and returns the complete batch sorted
by package path. Failure consumes pending work and leaves the output empty.
The coordinator owns publication, including incremental state and shader libraries.
Input fingerprints and serializer versions go directly into CookState.
The report exposes `PeakRetainedBytes` as `peakRetainedBytes`.

## Output transaction

A workspace has a root `CookManifest.bin` with workspace magic and
root-relative paths. `Content/` holds the virtual mount trees, registry,
runtime snapshot and shader library. `Metadata/` holds export evidence and
incremental state. State is excluded from the manifest and binds its exact
bytes. A missing or stale state forces recapture. A damaged, projected or
legacy manifest requires a fresh Cook root. No migration reader is installed.

The asset tool validates the target and any supplied Game receipt before opening the log or DDC.
Its defaults are project-relative `DerivedDataCache/Cook/<Platform>-<Architecture>/<Configuration>/`
and `Saved/Logs/Cook/<RunId>/`. Absolute `DURIN_COOK_DDC_ROOT` and
`DURIN_COOK_LOG_ROOT` overrides replace the parents above the target and
run ID. Set both and supply an external output for a read-only project.
Keep these roots disjoint. Removing a disposable Cook leaves both intact.
Only the workspace receives a recursive entry bound and redirect scan.
The filesystem DDC checks the directories of each requested key, including
namespace and bucket ancestors, without inventorying the persistent cache.

Core validates portable UTF-8 relative paths for both manifests and deployment.
The workspace rejects nested symbolic links and Windows reparse points,
including links between mounts. The store probes staged names on the output
volume before commit so aliases cannot overwrite another staged file or
cause retirement of a newly published file under an older spelling.

All save plans are detached before `ICookOutputStore` opens its transaction.
The local loose store enforces one writer per output root. Captured plans expose
read-only bytes and digests. The store checks target, order, path, summary,
extension and bulk metadata without decoding the captured package or hashing its
payload again. It compares staged
files byte for byte in chunks of at most 1 MiB with cancellation checks.
A conflicting alternate extension blocks publication. An extension change
can retire a sole alternate owned by the previous manifest by moving it into
the rollback transaction. The store retains overwritten bytes, commits segments before packages,
then the registry index and other auxiliary outputs, then `Metadata/CookState.bin`, and commits `CookManifest.bin` last. Failure or
cancellation before the manifest commit restores the prior closure in reverse
order. Unchanged validated plans preserve bytes and timestamps.
Only after manifest publication may paths owned solely by the previous
manifest be removed; unowned files are never cleanup candidates.

## Related documentation

- [Asset data lifecycle](../Packages/AssetDataLifecycle.md)
- [Cook command workflow](../../../Development/Tooling/DurinDevTool.md#project-cook)
- [Game export workflow](../../../Editor/Guides/ExportingGames.md)

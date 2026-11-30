# Asset Cooking and Publication

Summary: Define offline Cook inputs, dependency reuse, typed failures, and transactional output publication.

Last reviewed: 2026-11-18

## Coordinator and input ownership

Target interpretation and immutable operation capabilities follow
[target platform build policy](TargetPlatforms.md). Each run owns a copy of its
request before callbacks, including canonical material variant selections.
Family source roots own native recipe declarations; material configurations are
declared before Cook lookup. Unrelated family settings do not enter every DDC key.

Engine package capture prepares material programs and StaticMesh render/collision
products before Archive discovery/emission. Each asset owns `FCookedPlatformData`
keyed by target platform, including pending work, input stamps and detached bulk.
Serializers borrow completed products directly from the asset; there is no TLS
product table. Direct Engine package serialization uses the same preparation
entrypoint. Cancellation/failure drains work and clears the acquired entries
before returning without publication. Preparation does not depend on an accepted live material render
program or apply a compiled candidate to the asset.

`FCookContext::AddPackage` accepts canonical cooked package bytes; package
serialization captures any `FBulkData` ranges and produces the optional raw
segment. `AddRawPackage` admits an already laid-out opaque segment. Asset classes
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
full `ExportEvidence.json` and reduced `RuntimeCook.json` are PluginSnapshot CMNF
auxiliary outputs in that same transaction. Plugin assets follow ordinary retained references and Primary Asset
policy; there is no additional plugin root list. Native plugin programs join the
existing runtime Shader inventory and project library, even without retained
material assets. The tool publishes this library even for an empty asset set.
Cook preflight registry failures preserve the JSON report contract and include
registry errors and checked-but-blocked plugin dependency reasons.
The [deployment contract](../../../Workspace/Plugins.md#cooked-game-deployment)
owns native/configuration staging and detached startup admission.

Tool-hosted Game Cook accepts an explicit completed Game receipt. Projects decodes
its target identity into FGameCookTarget; FCookRequest owns a copied optional target
value, required when capturing deployment snapshots. Platform/architecture, project,
engine version, compiler ABI and the build-generated CookCompatibility contract
must match the host. Game configuration is independent: a Debug Editor host can
produce a Release Game Cook without loading Release Game DLLs. Host build/config/
variant are external evidence only; target configuration, GameBuild and exact
TargetReceiptSha256 bind the committed runtime snapshot and later native admission.

CookCompatibility is a conservative, configuration-independent source contract for
runtime/provider C++ and headers, plugin declarations, and DHT/schema inputs across
the workspace. Projects embeds the configure-time digest; receipts carry the same
value. Debug/Release and Editor/Game feature differences do not enter this digest;
existing field-retention and family schema rules still own serialization. Native
ABI, platform and engine checks remain separate. This is not a general binary ABI
promise or a replacement for family provider versions/DDC keys. Changes outside
this source contract still follow their existing input/version declarations.

Optional Game.DefaultData names an exact top-level DPrimaryDataAsset. The existing
project settings reader captures its scalar value independently of mount admission;
Cook resolves the path and expected asset type after catalog admission and adds
its package as a required root. Ordinary reflected references retain its dependency
closure. Missing objects, wrong types and required-root/NeverCook conflicts fail
before publication. Project configuration capture and ordinary package input hashes
cover changes to the entry and its references.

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
then compiles Material programs and the detached runtime library from the stable
files through ordinary provider invocations. It does not retain a whole-run source
copy or pin an invocation across the run. The standalone host keeps provider code
loaded through work completion and object/resource shutdown. Explicit fixed-input
service requests retain their no-fallback behavior.

Cook reachability resolves explicit, built-in, and registered external runtime
roots before traversal. Redirectors are authoring-only: references are rewritten
to final real identities and redirector packages are omitted. Missing targets,
cycles, type mismatches, corrupt aliases, duplicate output identities, or
incomplete reference projections fail before manifest publication.
External-store registration may supply a capture owner that retains the store
and provider code until `CaptureAssetReferenceStores` finishes all callbacks.
Reentrant retirement still rejects the capture, but cannot destroy a pinned
provider on its callback stack. Unregistration detaches the owner before running
its destructor. Other mutation/fix-up callbacks retain their caller lifetime
contract; a capture owner does not extend those operations automatically.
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

The coordinator discovers external root stores once, and inspects exact references
from stable package files. The standalone `BuildCookReachability` helper remains
an independent query for callers that need reachability without performing Cook.
It reports the full authored reference closure and does not supply persistent
incremental identity. The coordinator separately selects runtime packages using
the Cook retention policy: references through reflected top-level `EditorOnly`
fields remain validated build inputs but do not add runtime packages when those
fields are stripped. Unknown custom archive fields retain runtime dependencies.
Material function calls use this policy: nested function package bytes and schemas
invalidate the material Cook cache, while cooked materials load their accepted
program without function assets. Material and instance Cook recipe version 5
includes this dependency policy and invalidates pre-removal payloads. DMAT version
7 omits the obsolete authored Program version word; typed IR, generator, compiler
envelope and payload versions remain independently validated.

## Primary asset policy and cooked discovery

The coordinator loads the project's AssetManager settings and constructs the
configured native DAssetManager after reflection and authored catalog admission.
It invokes `ModifyCook` once before dependency discovery and
`ModifyCookReferences` for each retained runtime package. The latter adds the
bundle paths declared by primary assets in that package, as in UE's
[ModifyCookReferences](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/UAssetManager/ModifyCookReferences).
These management edges are not serialized hard/soft reference edges and do not
make ordinary runtime loads recursively expand soft references.

Rules use the same project defaults, non-default type fields and explicit per-ID
overrides as [Primary Asset Management](../Packages/PrimaryAssetManagement.md).
Representative content qualification must add non-default examples as explicit
Cook roots. A successful default-Level startup proves only its retained closure;
it does not prove an unreferenced material ships. Load complete catalog object
paths (which may differ from package leaf names), require material platform
programs, and check Shader/texture dependencies from the new generation. Use a
source-free Game delivery without ShaderBuild or authored Shader sources in
addition to an Editor Cook round-trip. Never broaden a project's plugin selection
to qualify optional plugin content; use an isolated opt-in fixture instead.

Unknown defers to ordinary Cook discovery; AlwaysCook adds managed packages;
NeverCook excludes optional soft and bundle references. Explicit, default-level
and external Cook roots, or retained hard dependencies, conflicting with
NeverCook fail the run before publication. Build-only inputs remain valid inputs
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

Cook writes the DAST front matter of every retained package, including generated
cells and incremental hits, to `CookedRegistry.bin`. Rows follow the manifest's
relative package path order and carry the main file digest. The v2 manifest
binds the index by kind, path, size and XXH128 digest. Publication stages the
index with the other auxiliary files and commits the manifest last.

Game bootstrap verifies the index and decodes its front matter with the DAST
registry reader, publishing primary IDs, bundle metadata, references and
fingerprints together before reflected default construction. Missing or corrupt
index data fails bootstrap before publication. The loader checks package bytes
against the committed digest when loading from storage. External bulk retains
its generation check at resource registration. Legacy v1 manifests use loose
package headers. Cook accepts DAST v11 and v12 inputs and writes v12 outputs.
See [runtime bootstrap](../Packages/AssetPackages.md#runtime-bootstrap).

The Win64 Release Game measurement below times catalog initialization after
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
Family hooks write declarations directly into this context. Material shader identity
and the canonical configuration set are each captured once through required request
values; material Cook schema version 7 invalidates packages predating the binary
MacOS Shader selection. For MacOS, the required Shader build identity also binds
the native Metal compiler and SDK provenance before package reuse. Texture and
Mesh schema evaluation does not parse material request values.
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
Material Begin snapshots every configuration on the game thread and submits
`FMaterialBuildOperation` requests; completed variants are encoded in canonical
order, independent of callback order. Neither path publishes live editor resources.
Texture preparation builds a detached product for the requested target; it never installs or serializes the running preview. Small/cooked-only paths and
explicit synchronous adapters remain supported. Without a running task scheduler,
detached adapters execute synchronously; ordinary load-time compilation retains its
existing policy.

`SerializeAssetPackageBytes` and `SerializeAssetPackageClosure` perform authored
encoding only. `FAssetPackageSerializationOptions` contains encoding rules: save
mode, editor-only retention, value overrides and field filtering. It has no Cook
target, input reader, scheduler or preparation-result channel.

`SerializeCookedPackageBytes` and `SerializeCookedPackageClosure` accept separate
`FCookPackagePreparationOptions` and serialization options. The Cook owner first
polls selected objects to completion, then supplies the target to the private
encoder, whose family serializers read asset-owned products. These explicit
synchronous entrypoints wait between polls; the scheduler itself does not wait. Ordinary capture never starts platform-data work. Prepared inputs
are revalidated after capture, before output buffers are replaced. The optional
`FCookPackagePreparationReport` is reset on every invocation and contains only
metrics. Both Cook serialization functions return `FObjectCookResult` directly.

`FCookPackagePreparationOptions` defaults to four outstanding preparation
reservations, 512 MiB of working reservations, and a separate 1 GiB retained-product
limit. Reserve before capturing inputs; completed operations release reservations
so later polls can admit queued work under smaller budgets. Mesh uses checked geometry/physics envelopes;
Material reserves 64 MiB per variant for snapshot, compilation and encoding overlap.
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

`PreSave` executes once per selected object before archive discovery/emission,
for authored and cooked saves. The persistent graph remains frozen: no new/deleted
exports, reparenting or generated packages. Hooks may adjust supported transient
save state but cannot rewrite authored state, accepted live programs or captured
build inputs. Mesh source/metadata/render and Material
parent/function revisions are checked before product consumption and after capture.
These guards supplement graph equality; direct untracked native writes remain
unsupported. Heavy construction/DDC work stays outside serialization and PreSave.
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

Object overrides prepare derived state without saving authored files. The common
publisher captures each retained package once. `FScopedOfflinePreparation` selects
ordinary synchronous load-time preparation and suppresses StaticMesh editor
compilation during offline loading. Explicit detached Cook preparation can run
asynchronously within that scope. Ordinary mutation/loading admission is unchanged.

Class schemas are evaluated before reuse without constructing assets. Object
`OnCookEvent(PlatformCookDependencies)` declarations and eligibility are evaluated
on a projection miss and recorded for reevaluation. Projection
`bCanReuseWithoutLoading` is independent of current dependency completeness and
output fingerprint comparison. Arbitrary instance-computed configuration/schema
values require loading and reevaluation each run; unchanged complete values can
still hit outputs without preparing or recapturing. Hooks with genuinely untracked
inputs set `bDependenciesComplete = false`; incompleteness propagates through
transitive build edges, while direct edges observe only source/bulk. Empty default
hooks follow the complete-declaration contract and need no family registration.

Declarations use stable logical names and these semantics:

- Source package and owned bulk identities are automatic. Hard package references
  are transitive build inputs; soft references affect runtime reachability without
  implicitly becoming build inputs.
- A direct package input observes its source and bulk, including redirect aliases
  and final target. A transitive input also visits its declared build inputs.
  Cycles terminate once per node. Build-only packages do not become runtime roots.
- External files are hashed during discovery and read again when requested; their
  locator is excluded from identity. Configuration and schema/producer values are owned canonical bytes.
  Preparation hooks read them through `FCookedPlatformData::ReadDeclaredInput`; undeclared
  access fails the run even if its immediate error is ignored.
- Names, kinds, lengths, and values are canonically framed. Family behavior
  versions, relevant reflected schema, target/profile, and editor retention are
  included. Process revisions, timestamps, absolute paths, scheduling, and DDC
  location are excluded. Native constructor defaults, custom serializers, build
  algorithms, and other unreflected behavior require an explicit class-schema or
  producer version bump; callback output is not automatically a complete recipe.

Built-in Texture2D, TextureCube, VolumeTexture, and StaticMesh declarations include
native builder versions. Material declares shader source/compiler
identity evaluated once per run without retaining source bytes; compiler calls
use ordinary stable files. Sky Light references are normal TextureCube package
dependencies; filtered lighting is transient GPU state, with no external IBL
payload. StaticMesh pending authored mutation remains an invalid offline input.

Class-owned `VersionCoveredClasses` explicitly qualifies exact class names after
an audit of inherited/nested native behavior. New subclasses do not inherit that
qualification implicitly. `UsedCustomVersions` identifies current local definitions,
including policy and Cook-only paths before projection reuse. Source-recorded GUIDs
also contribute their current local versions. Missing definitions fail discovery.
`ConstructedClasses` adds a bounded closure of reflected/native schemas even when
those classes are absent from authored exports. This metadata uses the object/type
system and introduces no separate evaluator registry.

Qualified packages hash only used custom versions and class-declared governing
configuration inputs. Unknown/incomplete class coverage retains all registered
versions and conservative request settings. Built-in texture leaves, StaticMesh and
material owners declare audited coverage; unaudited children such as expression,
import and BodySetup classes retain package fallback. Material owners conservatively
retain the material-domain versions. Build-only classes remain dependencies after
runtime stripping. Automatic hard imports remain transitive; explicit declarations
retain their direct/transitive semantics. Native behavior changes still require
an appropriate schema/version bump.

`CookState.bin` version 5 persists output dependencies and a separate input projection
table, including omitted/build-only packages. Projections bind source, bulk and current
reflected/native/version/schema inputs to object selections and descriptors. External
file descriptors keep locators separate from content identities. Class schemas are
recomputed each run. Earlier, invalid, duplicate, truncated or incompatible state
becomes a safe miss without legacy migration readers. Cook never repairs or resaves
authored inputs; authored package compatibility remains independent of CookState.

A hit additionally streams output size/digest verification and retains only output
metadata matched against the previous manifest. Missing/corrupt output is recaptured
and repaired. Missing/invalid prior manifests also force recapture. The store rechecks reuse
references under its writer lock before committing; a reference changed after discovery
fails publication rather than staging empty bytes. Byte-backed plans can still repair
corrupt output. Hits, fresh captures and dry
runs share dependency evaluation; retained runtime packages also produce the
auxiliary shader library. Package reports distinguish Cook hits, captures and omissions;
DDC hits and rebuilds belong to build operations. Retired v2 package statuses are accepted
only for reading older reports. All-omitted runs publish valid empty package manifests/state without
an unnecessary shader library.

Discovery limits are 65536 packages and graph/runtime edges, 256 MiB per read file, and
1 GiB of accounted retained input data. Dependency sets use at most 65536 records,
1 MiB per value, and 64 MiB encoded data; the prepared graph shares source hashes
across expansions. Cook state is bounded to 256 MiB and retained detached output bytes
to 1 GiB; metadata-only reuse references do not consume that output-byte budget.
These bound payload storage rather than total process RSS or native callback
allocations. The JSON `peakCapturedBytes` field accounts retained dependency values
and detached outputs; it excludes temporary codec/compiler buffers and ordinary
loader/resource allocations. Shader identity evaluation separately caps total source bytes at 512 MiB and checks
cancellation between directory entries, read chunks, and library requests.

## Results and failure ownership

`FObjectCookResult` separates generic typed failure/cancellation from completion.
Texture, mesh and material preparation share this result. Producer diagnostics
are returned by value rather than recovered from logs. Preparation has no
family-specific failure side channel or report-owned duplicate result.

Cook discovery retains its first `FCookInputFailure` in its own failure channel;
`FCookRunResult::InputDiagnostic` receives that owned record alongside the run
`FCookInputResult` status and diagnostic text. Package planning adapts preparation
errors once to its result; cancellation remains distinct. Dependency graphs adapt to Cook input
status without passing through asset read or write classifications. Cancellation, input write conflicts, file IO,
file/aggregate byte and package-count limits, unknown packages, undeclared
values and missing readers have typed codes with owned identities and limits.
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
output empty. A context with no reader also clears output before rejecting it.

Codec and graph results own typed errors, record/package identities, indices,
limits, and nested causes. Their output rules are:

| Result | Failure and publication behavior |
| --- | --- |
| `FCookDependencyCodecResult` | Encoding/decoding clear outputs; fingerprinting returns the same result and clears its output. Canonical ordering and byte framing are preserved. |
| `FCookDependencyGraphResult` | Initialization clears prepared nodes; expansion clears output records. Retains conflicting dependencies, aggregate counts, and codec causes. |
| `FCookStateResult` | Clears byte/state outputs; publishes only a complete candidate. Dependency framing errors remain distinct from payload errors. |
| `FCookManifestResult` | Encoding clears bytes; decoding resets the manifest. Encoding validates through decoding; errors retain size/checksum and target context. |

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

`FCookContext` owns pending package buffers and target settings, without a disk
output root. Its `AddPackage` overloads return `FCookPlanResult`, distinguishing
invalid path/source identity, empty bytes, duplicate path, invalid package and
projection failure. Errors retain the virtual path and complete serialization
result for projection failures; admission failure publishes no plan.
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
Finalization errors own the complete `FCookPlanError`, including nested asset or
path-resolution causes; successful finalization with an unexpected plan count
retains actual and expected counts instead. Both carry package and serializer
identity. Failed capture never reaches output publication; later runs reset the
cause without invalidating copies retained by callers. Formatting remains at the
run presentation boundary.
`FCookRunResult::Error` uses `ECookRunError`; its boolean success depends only
on `None`. Run disposition remains in `Status`, while `bDryRun` records request
mode separately. The coordinator writes typed codes for every terminal path.
`CookRunCodeName` preserves command/JSON code names, including successful
`dry-run` versus `succeeded`; no string code remains in the run result. Per-package
results also store no code or diagnostic text: command/JSON uses
`CookPackageStatusName` and `FormatCookPackageResult` with the structured status,
while package identity, serializer, stage and byte counts remain independent.
`FCookRunResult` stores no
diagnostic text; `FormatCookRunError` formats codes, owned identities, counts and
nested causes at command and test presentation boundaries. Fingerprint failures
retain their codec cause; output-budget failures retain requested package/bulk
bytes, retained bytes and the maximum. Failure injection captures stage/index
and at most 2048 bytes of external provider text.

Run preflight retains complete output-root, project-settings and default-level
path failures in `OutputRootCause`, `SettingsCause` and `DefaultLevelCause`.
Shader library failures retain their owned `ShaderDiagnostic`; cancellation is
propagated independently without a failure cause. Diagnostics are reset with the
rest of the result at the start of each run. Project settings
still expose their existing typed-code/text result and Cook does not reconstruct or classify that text.

`AddRawPackage` uses the same typed result, retaining package/segment byte counts
for empty payloads and the segment size/limit for oversized segments; raw
admission failures also leave pending plans unchanged. `TakeSavePlans` consumes
those buffers and returns canonical detached plans with `FCookPlanResult`. Invalid targets retain platform/profile, package
canonicalization retains the complete asset cause, and path resolution retains
the owned registry resolution result. Duplicates after canonicalization have a
distinct code. Failure consumes pending work and leaves the output empty. Direct
family callers use `PublishCookContext(Context, OutputRoot)`; production uses the
coordinator. Direct publication returns `FCookContextPublishResult`, distinguishing
finalization from publication failure while retaining the output root and complete
nested plan or store result. It has no string output parameter; the formatter
renders nested causes only at presentation. Both publish
through the same output store. The C++ retained-byte
metric is `PeakRetainedBytes`; JSON schema v1 keeps `peakCapturedBytes` and the
`rangeReadCount` field (always zero) for compatibility.

`FCookPublishResult` retains typed root/path/package/manifest/state causes when
those boundaries reject publication. `ValidationCause` retains request/plan,
opaque-segment, package-identity, raw-bulk-closure and auxiliary-output categories
with owned root/path, index and request target context. Rejection precedes output
creation. `OperationCause` separately retains
filesystem/cancellation operation classification, stage, owned path and available
system error code. `FCookPublishResult` has no engine-owned diagnostic text;
success derives from `ECookPublishError::None`. Caller-injected text is held only
in `InjectionCause`, bounded to 2048 bytes with stage/index context. The coordinator
preserves the complete failed result in `FCookRunResult::PublicationCause` before
presentation formatting. Status and transaction timing remain independent
from the cause; existing cleanup and manifest-last publication order are unchanged.

The package publisher uses the stable `engine-package` identity and its own
serializer version (currently 4). Native class schemas own behavior versions.
CookState uses `Serializer`/`SerializerVersion`; there is no retained contributor
or family-producer compatibility word. Only the current state format is decoded;
older state is discarded and outputs are recooked. Family recipe, function,
constants and payload versions remain explicit dependency values.

## Output transaction

All save plans are detached before `ICookOutputStore` opens its transaction.
The local loose store enforces one writer per output root, stages and validates
every changed file, retains overwritten bytes, commits segments before packages,
then the registry index and other auxiliary outputs, then `CookState.bin`, and commits `CookManifest.bin` last. Failure or
cancellation before the manifest commit restores the prior closure in reverse
order. Unchanged validated plans preserve bytes and timestamps.
Only after manifest publication may paths owned solely by the previous
manifest be removed; unowned files are never cleanup candidates.

## Related documentation

- [Asset data lifecycle](../Packages/AssetDataLifecycle.md)
- [Cook command workflow](../../../Development/Tooling/DurinDevTool.md#project-cook)
- [Game export workflow](../../../Editor/Guides/ExportingGames.md)

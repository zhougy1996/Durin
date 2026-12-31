# Shader Cache

Summary: Define authored ShaderBuild caching and compiler-free cooked Shader delivery.

Modules: Engine, RenderCore, ShaderBuild, DerivedDataCache, RHI

Last reviewed: 2026-12-30

Engine owns Global and Material Shader maps and submits live work through
`FShaderCompilingManager`. ShaderBuild owns source resolution, Slang compilation,
job reuse and compilation of the native Cook inventory. It uses the
[shared DDC protocol](../../Assets/Build/DerivedDataBuild.md#ownership).
RenderCore owns request values, runtime shader resources and cooked delivery.
ShaderFormat validates target artifacts.

Plugin shader source roots are descriptor-derived `/Plugins/<Id>/` mounts,
published from Projects' frozen resource snapshot before ShaderBuild freezes
its registry. They use the same dependency/source fingerprints and writable
host cache namespaces as other mounted shaders; plugin installations receive
no derived writes. See [plugin resources](../../../Workspace/Plugins.md#plugin-content-shaders-and-configuration).

## Results and diagnostics

Each request returns a terminal `EShaderBuildStatus`, ordered diagnostics and,
on success, the complete set of requested stages. Success may include warnings.
Failure and cancellation publish no partial stages. Cancellation carries no
diagnostics and permits retry. Cook and Material preparation preserve this
distinction and propagate compiler diagnostics, including source locations.
Bound diagnostic counts and text. Use structured status for control flow.

Each `FShaderCompilerOutput` identifies its stage, entry point and target.
Its parameter map associates unique emitted names with set, binding, extent
and allocation class. The physical interface supplies exact descriptor types.
The output hash covers the byte digest, output format,
frequency, source entry and name-ordered allocations. Successful diagnostics
survive cache round trips.

Failed map initialization discards the candidate. The registered
inventory and target remain frozen for the lifetime of the process.


## Storage layers and ownership

Dependency manifests are disposable machine-local hints. Missing, stale or
invalid data requires fresh resolution. Portable compiled stages and native
libraries can be reused across sessions. In-process caches must remain bounded.

Published stages are immutable and remain usable after the builder, cache entry
or another consumer releases its copy. Local and cached results must agree on
code, reflected parameters, physical interface and identity. Parameter names
affect compiler output identity. Renaming a resource alone preserves its
physical shader identity. Static uniform membership requires explicit compile
options. Translation to a native library produces a distinct stage.

## Portable identity

ShaderBuild resolves mounted files, generated sources and immutable snapshots
under the same dependency rules. A source tree identifies sorted virtual paths
and their content. Generated source contributes its own bytes. Physical mount
locations and file timestamps can guide local discovery only.

The compiler, in-memory cache and DDC use one compile action identity. It covers
the source tree, virtual root, ordered search paths, target settings, producer
and adapter versions, entry points and frequencies, normalized macros
and static uniform assignments. Host layout signatures stay with shader maps. A change to discovery
alone need not invalidate an equivalent compiled result.

Generated requests can declare up to 64 source trees. Verify each fingerprint
in its declared environment and reject conflicting files. Every caller must
be allowed to import the resolved dependencies, including on shared work.
The generated source replaces the environment root in a complete closure.
Source location and naming conventions grant no extra permissions.


## Package compiled-output payload

The `DSHD` schema-18 little-endian header stores magic, schema, byte-order
marker, storage mode, target and entry count. The library stores the ordered
entry names, stage, group size, debug name, byte digest, physical
descriptors, opaque platform bytes and complete shader identity. Each descriptor
records set, binding, type, extent, shape, uniform minimum, static
assignment and a constant layout digest. The owning stage supplies visibility. The Editor writes shared metadata with
references to library bytes. Compiler parameter names stay in the Editor.
Cooked material maps and DSHD use the same interface codec. See the
[compiled-stage contract](GlobalShaders.md#global-shader-map-publication).

The request supports 1–32 stages. A stage permits at most 64 MiB code, 65,536
resource bindings, 32 KiB per string and descriptor
indices through 65,535. The whole
compiled output permits at most 256 MiB. Decode validates header versions, request
identity and ordering, enum masks, all counts and length arithmetic, reserved
fields, target code shape, recomputed code hashes, descriptor bounds, opaque
metadata compatibility, complete shader identity, and complete byte consumption
before publishing a candidate. ShaderFormat owns code and metadata admission.

Archive decode failure leaves the caller output empty. Code and stage metadata
must be accepted together.

## Request flow and failure policy

Validate the request and its import permissions even on cache hits. Explicit
source snapshots supply immutable bytes with no live-file fallback. An expected
fingerprint constrains the accepted content. It does not reserve a cached
snapshot. After a reload, revalidate affected sources. Incomplete change
information or changes to import resolution require conservative invalidation.
Never compile changed bytes under an earlier identity.

Force recompilation bypasses final output reuse while preserving source
validation. Reject invalid cached products. When local building is allowed,
recover with a bounded rebuild and report its diagnostic on failure. Only
successful products may enter the cache. A failed cache write leaves a usable
compiler result valid.

The source closure allows up to 65,536 files, 64 MiB per file and 512 MiB total.
Generated roots are limited to 1 MiB. Apply `MaximumOutputBytes` to the complete
product, including metadata, on every path. Engine also bounds aggregate
retained output.

## Concurrency and lifecycle

Engine controls group order, concurrency and publication. Mounted requests
take their source path from `FShaderCompileOptions::VirtualShaderPath`.
The asset compiling manager controls ordinary material admission. Engine
assigns each material or global batch a compilation ID. The same results
table tracks translation and pending job counts. The manager stores each
result on its logical job. Job indices identify callback destinations.
They do not determine shader resource slots.
A material being translated stays outstanding until Engine registers the
entire stage set or reports translation failure. Registration precedes
submission so inline results cannot complete a partially registered batch.

The manager dispatches urgent jobs before normal jobs. Both queues share
one in-flight limit based on the Core worker count. A host without a task
scheduler runs one synchronous job at a time. Synchronous tool calls bypass
the batch queues and must finish before the host unloads ShaderBuild.

Callbacks decrement the batch count after recording their result.
RenderCore assigns slots in logical processing order and deduplicates
outputs within a map by compiler output hash and RHI shader identity.
A raw code hash alone cannot distinguish different entry points and
physical interfaces.
Targeted and full waits use the manager's condition variable and check
the results table. Waiting for one ID leaves other results available.
The render thread only checks readiness. The game thread can finalize
completed maps within the asset processing budget.

ShaderBuild checks import permissions before looking up an input hash.
Equivalent requests join a waiting list on the running job. Forced builds
stay separate from ordinary reuse. After removing the job under the table
lock, ShaderBuild checks each destination's output budget and delivers the
result outside the lock. A result can arrive during submission. A Metal
library destination continues through its own native stages.

Detaching the last material consumer removes the active lookup immediately.
A retry can start while the discarded batch drains under its original ID.
The manager drops queued stages. Translation and submitted work can finish
without publishing or affecting the retry. Superseded global batches follow
the same discard rule. RHI release discards undelivered results and waits for
outstanding batches before clearing resident maps and global shaders. This
leaves the manager available for RHI reinitialization.

DDC schedules preparation and builds at the selected priority. A synchronous
material wait raises the priority of stages still awaiting submission.
Joining or leaving a running job never changes its priority. Cache I/O must
leave workers available. Respect Slang context ownership and thread affinity.
The host ends submission before destroying the builder. Destruction joins
source warmup and drains both DDC priority groups through native completion.

Engine rejects obsolete results. Global shaders and
[material maps](../Materials/MaterialShaderStages.md#independent-stage-products)
publish complete sets. Authored compilation requires ShaderBuild. RenderCore has no Slang or DerivedDataCache dependency,
and DurinGame requires neither ShaderBuild nor DDC.

## Cooked delivery

MacOS Game selects `MetalLibraryShaderTarget`. Authoring and EditorValidation
use `MslSource`. Both profiles require MSL 2.1 for native `texture_buffer`.
The source and binary settings digests changed together. Recook content
from the earlier profiles before loading it. The translator, binding map
validator and replay share one Metal slot classification. Typed buffer views
consume texture slots while preserving their logical access and numeric class.
ShaderBuild first
reuses the ordinary MSL stage product, then submits an independent
`Durin.Metal.Library` build action through a continuation. The native action
keys explicit MSL bytes, immutable binary profile and compiler/SDK version and
build provenance. Host installation/scratch paths are excluded. It stores one
opaque library per stage in the Shader DDC bucket; physical descriptors, entry
and compact binding metadata remain with the final Shader artifact. Force
bypasses both source and library reuse. Strict binary requests never substitute
source output when native production fails.

The Metal translator preserves floating-point addition and subtraction order
for split world coordinates and selects `metal::precise::fmod` for SPIR-V
`OpFRem`. These rules apply to generated MSL in Editor and Game. Changes to
them require a Metal translation revision bump and a fresh cook. Other fast
math optimizations remain enabled.

The native producer explicitly selects Xcode's `Metal` toolchain, bounds active
processes and producers to two, captures at most 16 KiB of diagnostics, and
cancels/reaps its process group on cancellation or a 120-second deadline. Source
constants are limited to 1 MiB, intermediate and library output to 64 MiB each;
the caller's aggregate output budget still applies. Native action cache hits
need no producer execution once its explicit provenance has been captured.
The default high-level binary request discovers that provenance locally.
An owner can capture `GetNativeLibraryProducerIdentity` earlier and supply it as
`FShaderBuildRequestOptions::NativeProducerIdentity`. That path performs no SDK
discovery. `bNativeCacheOnly` requires explicit provenance and forbids native
local execution; a miss or corrupt value fails rather than invoking tools.
Source-only requests and forced cache-only requests reject those options.

Cook freezes the target-eligible non-Material request inventory and asks
ShaderBuild to resolve each exact request through the ordinary memory/DDC/
compiler path. It publishes `Shaders/ShaderLibrary.dslb` in the same Cook
transaction as packages and records it in `CookManifest.bin`.

RenderCore scopes `FShaderLibraryCooker` to the owner thread. ShaderBuild
returns completed native maps through a sink. Material preparation produces
detached resource references and logical package bytes. Saving the owning
export registers code and associates each resource with the package.
Closing the scope releases the archive and restores any enclosing session.

`DSLB` schema 27 targets one platform and profile. Its 60-byte header contains
counts, file size and a digest over the header prefix and four sorted directories.
A 64-byte request row identifies the request, range, production provenance
and payload digest. Resource and code rows each use a 16-byte content hash
and two 64-bit range fields. Each 32-byte association pairs the XXH128 of a
virtual package path with a resource hash. Game skips the association index.
Payloads are aligned to 16 bytes. Recook all outputs after this format change.

RenderCore verifies and pins the previous library against the published
manifest. Only associations for reused packages carry forward. New saves
supply current associations, and native requests are collected afresh.
The coordinator publishes the resulting buffer alongside package outputs.

`ResourceHash` covers canonical DSHD metadata including target, entries,
physical interfaces and code hashes. Each `CodeHash` addresses one binary
across all maps. Different interfaces can share code and still occupy distinct
slots. New registrations compare same-hash contents and reject conflicts.
Registered parameter signature v9 hashes fields in emitted name order. It
covers emitted names, logical parameter types, extents, optionality, static
assignments, constant buffer sizes and layout hashes. Source spelling belongs
to the source fingerprint. Reflected resource shapes belong to the physical
shader layout.

Library admission verifies the directory digest, bounds and required requests.
The first load of a resource validates its metadata and code references.
Maps loaded from the same library share a live `FShaderMapResource` and its
lazy RHI slots. Weak cache entries let resources expire. A retained resource
pins the original library and can outlive its typed map. Device creation
reads and verifies the binary on demand.

At RHI exit Engine clears the material map registry and releases global
shader resources after the rendering thread stops.

Launch selects one immutable Shader-data domain before demand. Authored mode
uses the module; Cooked Game mode opens only the qualified library below the
Cook root. Missing, corrupt, incomplete, wrong-target, or wrong-profile data is
a bounded content failure and never falls back to source, manifests, DDC, Slang,
or a compiler module. Material `ProgramData` remains package-owned. MacOS Game
libraries and material programs from the former MSL profile require recooking.
The native loader reads binary bytes and resolves the recorded function;
`metallib` loading does not imply that device-specific PSOs are already created.

Slang validates constant members before discarding its reflection. The
uniform layout digest covers size and ordered member names, offsets and sizes.
Static assignments, descriptor shape and uniform requirements survive Cook.
Game checks the artifact identity using the recorded code digest before
publication. It checks the actual code on demand. Bound member ranks resolve
to typed target storage without reconstructing a compiler map. See the
[parameter contract](ShaderParameters.md#registered-parameter-layouts).

## Compatibility

Runtime request identity has its own hash version, independent of the DSLB file
schema. Changing the container layout does not change request membership keys.
Request identity version 6 includes each registered member's semantic parameter
schema identity. Each registered type validates the shared compiler output
when constructing its map. DSLB v27 and DMSM v27 use the same RenderCore
ShaderMap archive. It starts with the resource hash, then binding content v2,
the logical entry count and entries sorted by type, permutation and factory.
Each entry references a resource slot and stores a schema identity followed
by one 32-bit member rank per physical descriptor. The selected stage supplies
the count, coordinates, types and array extents. Descriptors are strictly
ordered by set and binding. Member ranks may occur in any order.
Resource slots follow stage identity order with entry and debug names as
tie breakers. Remapping keeps resource identity independent of logical names
and compilation order. DSHD v18 stores the target once for the set.
Ordinary and global requests allow 32 members with permutation zero and no
factory. Maps allow up to 64 shaders. Material stages allow up to 256
descriptors. Registered keys and physical interfaces must match, and every
slot must be referenced.
Rebuild earlier libraries and packages together even
when shader types and entry names are unchanged. The compile algorithm revision is 8.

DSHD and DSLB omit the producer version word. Algorithm or compiler upgrades invalidate
build/Cook identity without rejecting compatible existing payloads or libraries.
Magic, schema, byte-order marker, target/code format, request membership, descriptor
and binding-remap semantics, bounds and content digests remain validation gates.
Cook input and library production identities include the compile build identity,
private library production revision, adapter version/constants/output schemas,
DSHD and DSLB schemas, plus the appropriate sources or runtime requests.

The former variant directories, per-entry-point `.spv` files, and
`.reflect.json` sidecars are neither read nor migrated. Disposable old data is a
cold miss. Payload readability changes bump schema; output-semantic changes bump
builder/key identity even when the payload remains readable.

Loading owners can retain the same ShaderMap and pipeline resources through
[load preparation](../Pipeline/LoadPreparation.md) before covered scene drawing.

## Related Documentation

- [Global Shaders](GlobalShaders.md)
- [Asset Data Lifecycle](../../Assets/Packages/AssetDataLifecycle.md)
- [File I/O](../../Core/FileIO.md)
- [Runtime Variants](../../../Development/Build/RuntimeVariants.md)

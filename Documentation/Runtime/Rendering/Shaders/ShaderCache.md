# Shader Cache

Summary: Define authored ShaderBuild caching and compiler-free cooked Shader delivery.

Modules: Engine, RenderCore, ShaderBuild, DerivedDataCache, RHI

Last reviewed: 2026-12-28

ShaderBuild owns Slang dependency resolution, compilation, request coalescing,
dependency manifests, DDC orchestration, and cooked-library production.
RenderCore owns runtime requests, the `DSLB` reader, shader-map resource
code and RHI publication. Its compiler result conversion, `DSHD` encoding
and cooked-library writer are Editor-only. ShaderFormat retains metadata
decoding and shared code resolution in both variants. Cache decoding and
Metal library conversion require Editor. Engine owns typed Global/Material
maps and their preparation. Editor Engine registers `FShaderCompilingManager`
directly with the asset compilation framework.
DerivedDataCache owns immutable build definitions, build sessions, and the
shared lookup/resolve/build/validate/cache protocol. Its public cache boundary
uses structured `FCacheRecord` values; encoding, compression, validation, and byte
storage remain private. Sessions accept inline or Core task scheduler adapters.
ShaderBuild registers its Shader compilation and Metal library functions under
the [shared protocol](../../Assets/Build/DerivedDataBuild.md#ownership) and owns
Shader policy, compiler scheduling, and single-flight.

Plugin shader source roots are descriptor-derived `/Plugins/<Id>/` mounts,
published from Projects' frozen resource snapshot before ShaderBuild freezes
its registry. They use the same dependency/source fingerprints and writable
host cache namespaces as other mounted shaders; plugin installations receive
no derived writes. See [plugin resources](../../../Workspace/Plugins.md#plugin-content-shaders-and-configuration).

## Results and diagnostics

`FShaderCompilerResult` is shared by direct compilation, synchronous ShaderBuild,
asynchronous completion, shared-output assembly, and manager job groups. It owns
compiled stages, a terminal `EShaderBuildStatus`, and an ordered
`std::vector<FShaderCompilerError> Errors`. Success can include warnings; failure
and cancellation do not publish partial stages. Cancellation carries no diagnostics.
Each compiler diagnostic owns its message and optional source path, line and
highlighting fields. Compiler messages retain their wording rather than acquiring
a second Shader-wide error-code taxonomy. Source extraction is for navigation,
not control-flow classification. Diagnostic count and external text are bounded.

Each requested entry publishes an `FShaderCompilerOutput`. Its code carries
the immutable stage, entry and target. Its shared `FShaderParameterMap` maps
unique emitted names to set, binding, extent and descriptor type. The output
hash covers the byte digest, output format, frequency, source entry and
name-ordered allocations. Code deduplication uses only the byte digest.
Native Metal publication shares the MSL parameter map and metadata and
recomputes the artifact and output hashes.

`FShaderOperationResult` is `std::expected<void, std::string>` for non-compilation
validation. Filesystem adapters format the `FFileSystemError` at that boundary.
Shader map lookups use render resource availability to report pending preparation.
Cook returns its own result and writes the prepared bulk data on success.
Runtime resource creation uses its existing category, reason, identity and retry
dependencies for control flow and failure fingerprints. Diagnostic wording does
not determine retries or resource failure identity.

Compile execution failures transport the same diagnostic array through transient
DDC observations; partial products and failures are never persisted. Successful
output diagnostics use build metadata and survive cache-record round trips.
Material assembly copies each compiler message into its existing qualified
material diagnostics without a nested Shader cause or a generic failure prefix.
Material Cook preparation preserves cancellation independently of its payload.

Cook stops discovery when Shader input capture fails and preserves its diagnostic;
it propagates Shader cancellation directly rather than polling again to classify
it. Material translation and compilation expose `EMaterialProgramStatus`, and
cancellation produces no error diagnostic or cacheable product. Render-resource
slots also retain cancellation separately, report no failure and permit retry.

Binding may retain a valid prefix on failure; layouts and MaterialShaderMaps
publish only complete candidates, and failed ShaderMap initialization resets
the map. Payload codecs and cooked registration clear failed output; retirement
after inventory freeze retains the registration handle on failure.
The frozen target and requests survive `ShutdownShaderData` for the
lifetime of the process. Tests that require a fresh inventory run in
separate processes under `RenderShaderInventoryCharacterizationTests`.

Behavior tests assert completion state, publication, cancellation and structured
source locations. Text assertions are limited to diagnostic formatting and transport
contracts; diagnostic wording never substitutes for a control-flow reason.

## Storage layers and ownership

The runtime uses bounded or reclaimable layers:

- ShaderBuild-private, machine-local dependency manifests;
- one portable DDC value for each exact compiled-output request;
- an independent native-library DDC product for each source/profile/producer recipe;
- a 128-entry in-process compiled-output LRU;
- weak Shader-map resource entries retained only by live Shader maps.

Dependency manifests remain beneath the registered mount's private cache root:

```text
<MountCache>/<VirtualShader>.slang/Manifests/<DependencyKey>.json
```

They store normalized physical paths, sizes, modification times, content hashes,
and the paired virtual dependency identities. They are a local fingerprint-reuse
optimization, not portable DDC data. Missing, old-schema, malformed, or stale
manifests are reparsed and replaced atomically. A warm manifest validates
unchanged size/time facts without reading source contents.

Compiled output uses the generic DDC bucket `Shader`. Its key is
a canonical lowercase XXH3-128 identity and its filesystem backend currently
maps that opaque key to the ordinary two-character-sharded `.bin` object layout.
RenderCore never constructs or observes that physical path; ShaderBuild uses
the build protocol for compiled outputs.

`FShaderCode::GetCode()` exposes an immutable `FSharedByteBuffer` by reference.
Stage copies share physical metadata and bytecode. Compiler
output, LRU entries, single-flight results, cooked inputs and RHI readers share
immutable bytecode. Slang adopts its copied blob buffer; its reflection word
conversion remains a separate recipe cost. Package decoding adopts decoded
bytes without changing the package format.

ShaderBuild finalizes each stage after parameter-space relocation, static
uniform assignment and target translation. Only explicit compile options assign
static membership to reflected resources. The ordered mapping from shader
names to static slots and resource indices participates in both the memory
output key and the serialized compile options. A native Metal library is a new stage and gets its own identity.
`ShaderFormat::FinalizeShaderCode` checks the final artifact and publishes
`CodeHash` and `ShaderIdentity`. It consumes an `FShaderStageBuilder` and returns
a complete `FShaderCode` or an error. Published stages can only be replaced
as a whole. Native Metal library production shares the immutable MSL metadata,
including physical descriptors and the native binding map. It retains separate library
bytes, target and hashes. Neither stage depends on the other remaining alive.

Paths and macros select compiler jobs. Each initialized map owns its resource
and indexes the published stages. The device shares shaders by stage identity
across independent maps. An existing map slot returns its device shader
directly. Minimal pipeline IDs can still be reused within a mesh batch.
ShaderBuild also provides the private `Shader.Output` representation.
Bounded metadata describes ordered source/binary entries, frequencies and hashes;
even indexed values retain code storage and odd indexed values hold the
per-entry descriptor. Each compiler record stores the physical interface
once, followed by parameter names in descriptor order and the compiler output
hash. Assembly reconstructs the compiler map and validates its canonical
allocations. Names affect compiler output identity. Changing a resource name
alone leaves the physical shader identity unchanged.
It retains shared code blocks, including cache-record subviews. Local and
cached results use the same validator for code, interface, artifact identity
and output hash before dispatch to subscribers.
Production sessions return this representation directly. The compiled-output
archive remains a separate package/Cook codec.

## Portable identity

The source-tree signature is built from the sorted registered virtual dependency
paths and their content hashes. It excludes physical checkout paths, mount cache
roots, timestamps, cache locations, dependency discovery order, and worker order.
Equivalent source closures mounted from different physical roots therefore have
the same portable identity.

ShaderBuild's `IShaderBuildModule::GetBuildVersion()` returns a nonzero opaque
64-bit producer identity, stable until shutdown and compared for equality only.
It combines private compile/reflection revisions with the Slang build tag and,
on macOS, the SPIRV-Cross dependency and private Metal translation revision.
Compiler environment text identifies the toolchain; algorithm revisions remain
private to ShaderBuild. Variant (version 11), dependency (version 4), request and
memory-cache identities include the composed build identity.

The session carries a named 64-bit `BuilderVersion` constant and verifies it
against the compiler service before decoding recipe options. Adapter function
version 9, constants schema 9 and `Shader.Output` schema 17 have independent
ownership. `GetCompileAdapterVersion()` exposes those contracts to authored
Material fingerprints separately from the build identity. One descriptor supplies
registration and test action construction.
The `Options` byte constant has a 1 MiB bound. It stores the version,
root virtual path, compiler environment, target
identity, generated-source flag, ordered entry-point/frequency
pairs with a 128-bit parameter signature per entry (zero on disk denotes
absence), up to 256 static uniform assignments in shader-name order, normalized
macro name/value-presence/value triples, and ordered virtual search roots. Counts and integers are fixed-width little endian; strings are
length-prefixed. Force policy remains outside production identity.

`Options`, `Shader.Output` and `DSHD` use the same 32-byte target identity.
`ShaderCompiledOutput::WriteTarget` and `ReadTarget` encode four 32-bit tags
(platform, backend, intermediate format, output format) followed by the low
and high 64-bit halves of the settings digest. Each container checks its own
schema and allowed target.

Generated Shader roots add the generated source-content hash to the portable
source-tree signature. Imported files still use sorted registered virtual paths
and content hashes. The local import manifest may use physical facts and a source
path hint, but those values do not enter the compiled-output DDC identity.
Recovered imports are rechecked against the caller's virtual-prefix allowlist.

Generated requests may declare `ExpectedSourceTree` and up to 64 total source
roots through `AdditionalSourceTrees`. ShaderBuild verifies each root under its
declared entry/macro context, then merges the captured files and search roots
within the existing file/byte limits. Conflicting duplicate contents reject.
Caller-supplied artifacts must contain every declared root; verification never
fills missing captured files from disk. The complete verified union enters the
portable source identity and supplies the compiler's immutable filesystem.
Material VF registration uses this contract for geometry sources outside the
base compiler-environment closure.

## Package compiled-output payload

The `DSHD` schema-16 little-endian header stores magic, schema, byte-order
marker, storage mode, target and entry count. The library stores the ordered
entry names, stage, code format, group size, debug name, byte digest, physical
descriptors, opaque platform bytes and complete shader identity. Each descriptor
records visibility, set, binding, type, extent, shape, uniform minimum, static
assignment and a constant layout digest. The Editor writes shared metadata with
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

Archive decode failure leaves the caller output empty; code and stage metadata
are never independently published or accepted. Session cache records instead
use the shared-output validator; rejection triggers one uncached compile.

## Request flow and failure policy

The ShaderBuild compile service performs:

1. macro validation and existing identical-request single-flight admission;
2. local dependency-manifest validation or captured-artifact dependency resolution;
3. explicit definition/action construction and in-process output-LRU query;
4. session lookup, cache-record integrity and shader metadata/block validation;
5. on a miss, bounded capture and verification of the identified closure;
6. registered compilation using only explicit constants and captured byte inputs;
7. immutable shared output and optional cache-record persistence;
8. compiler-output assembly retaining bytecode, then LRU admission.

Mounted-source resolution checks expected size and content hash before binding
immutable files to the compiler. A changed file fails with
`DependencyContentConflict`; newer bytes never compile under the earlier key.
The compiler uses the captured filesystem without a live-file fallback. Already
captured source requests and generated roots use the same definition/executor;
physical source paths are mapped to registered virtual identities when available.
Module identities omit `.slang`; captured file names retain it. The resolver
stores ordered virtual paths in the bounded `FileTable` input value, with empty
generic metadata, and aliases immutable capture buffers into `File/<ordinal>`
values. Optional generated source occupies its own value. Explicit admission
supports the existing 65,536-file limit and 4,096-byte path bound; descriptor
bytes count against the aggregate input byte budget. The
function restores the compiler filesystem map by retaining the same immutable
blocks, without copying file contents. It recomputes the
portable closure/variant identity before compiling, including generated root
bytes, and rejects mismatches. No typed options or product sidecar crosses DDC.
Warm hits skip capture/compilation; manifest validation still inspects file facts.

Force recompile bypasses memory and persistent output reuse, retains dependency
validation, and best-effort replaces the same key. Compiler or validation failure
never enters cache or LRU. Encode/Put failure is diagnosed and counted without
invalidating a usable compiler result. Statistics distinguish memory hits,
validated cache hits, compilations, corrupt misses, and store failures. The
`ContentReads` statistic counts fingerprint-cache hashing reads, not all compiler
or capture filesystem reads. Requests perform no cache scan, eviction or Trim.

## Concurrency and lifecycle

DDC Get and Put hold a shared lock for their logical bucket. The weak-entry lock
registry does not grow with every historical bucket, and its short mutex never
covers filesystem I/O. Different buckets and same-bucket operations may progress
concurrently. Atomic replacement gives identical writers last-writer-wins
publication and readers a prior or new complete object.

ShaderBuild owns single-flight records, compiler contexts, memory caching, and
shutdown. Mounted and generated requests share subscriber admission, compiler
flights, completion/repair and the output LRU. Public live jobs enter through
Engine's `FShaderCompilingManager::SubmitJobs`; generated batches and mounted
global Shader requests share bounded dispatch, indexed result assembly, priority,
cancellation and end-boundary waits. Engine admits up to 128 jobs per group and
runs up to two of its jobs concurrently. It passes the remaining retained-output
allowance to generated jobs and checks aggregate retained output as jobs finish.
ShaderBuild tracks subscribers and compiler flights across groups for coalescing
and retirement.
Synchronous compilation submits through the same manager and waits at the caller
boundary. Backend submission methods on `IShaderBuildModule` are private to the
manager; the old public synchronous module entry points are removed.
Callers own their material/asset operations. Filesystem-backed
mounted source discovery uses a per-input identity gate; it covers neither
compilation nor DDC I/O. Other source identities prepare independently.
Each Slang compiler/resolver call exclusively leases a global session; all derived
objects are destroyed before returning that lease. Idle contexts are reused only
within their originating thread lifetime; asynchronous continuations never migrate
a pooled Slang context between threads. Pool locks cover only the idle
inventory, with at most four idle sessions retained per pool. Active contexts follow
the caller's worker/admission budget; acquisition creates a context when none is
idle instead of blocking a worker behind another compilation.
Thread identity uses a retained per-thread token rather than `std::thread::id`,
which may be recycled after a thread exits. A new thread therefore cannot inherit
a departed thread's Slang context even if the OS reuses its identifier.
Shutdown requires all calls and their leases to drain before destroying the builder. Module startup
constructs the compiler service and freezes registration before constructing the
builder. Shutdown closes admission, cancels accepted subscribers, drains the shared
compiler-flight owners once, and joins each subscriber's own preparation and delivery
before releasing service sessions and compiler contexts.
Requests retain captured resolvers; their input description runs in the build
session. Synchronous callers use a DDC request owner and wait before reading
completion, independently of whether the session executes inline.

Filesystem-backed generated requests validate dependencies and imports before
single-flight admission using the complete output identity. Captured-source requests
include source contents, artifact contents, ordered search roots, normalized macros,
entry points/stages, compiler identity, and import policy in their flight identity.
Generated roots use the `/Generated/` namespace. Optional source-tree descriptions
carry the caller's fingerprint, entry points/stages, macros and complete-closure
declaration; ShaderBuild verifies those bytes without material-specific defaults.
Compiler flights use a request-owner submission barrier acquired before publishing
the joinable flight, preserving request end across inline completion and hit repair.
Forced and ordinary requests have separate flights. Each subscriber owns
one move-only handle with nonblocking cancellation, mutable priority and explicit
wait. Each subscriber receives one terminal callback, which can run inline before
submission returns. Source validation returns a validated recipe before output
lookup. Only a newly admitted flight leader
encodes its DDC definition and creates the captured resolver. Macro options are
normalized once for that recipe. Flight priority is the highest
live subscriber priority. Task-backed DDC sessions release dispatch workers while
cache I/O progresses. Synchronous APIs submit through the same pipeline
and wait at their caller boundary. With Core scheduling available, shared results
publish independent delivery tasks on each subscriber's own owner; producer completion
does not execute peer business callbacks. The Core-off fallback delivers inline.
Delivery publication begins a barrier under the flight membership lock before removing
the subscriber and clearing its producer reference. Wait uses that reference to
help an attached producer, then joins the subscriber owner and callback. The
publication barrier keeps Wait pending until delivery is registered.

The subscriber records cancellation atomically, detaches under the flight membership
lock, and delivers a canceled result. Other subscribers can continue to receive the
flight's output. The last cancellation removes the flight from joinable lookup.
ShaderBuild retains an already submitted producer through DDC completion. A
successful producer can still populate DDC when its build policy allows storage.
A detached subscriber can finish waiting before the producer retires, and builder
shutdown drains the remaining producer owners. The subscriber request owner tracks
delivery and native work through retirement. Terminal subscribers reject late
results before entering native compilation. Self/ancestor callback waits return
`WouldBlock`, and waiting for a completed peer is supported.

ShaderBuild bounds the materialized dependency closure for each build to 65,536
files, 64 MiB per file, and 512 MiB total. A generated root source has its own
1 MiB limit. The DDC session input budget covers the dependency bytes, the
generated source, and the bounded file table. Cache dispatch has independent
[operation and retained-byte budgets](../../Assets/Build/DerivedDataBuild.md#sessions-and-lifecycle).

The ShaderBuild output LRU retains up to 128 entries and 256 MiB of output data.
`MaximumOutputBytes` applies to the complete build product on both DDC and LRU
paths through the same output-limit validation, including descriptors and names.
The LRU retains the immutable build output alongside the typed result and charges
serialized data, physical descriptors and Metal binding allocations.
Shader code buffers remain shared.
Material scheduling coalesces consumers before launching work. Success and failure completion wake waiters and remove the record, allowing
retries. Unexpected recipe exceptions become generic failure completions; source-preparation
exceptions also deliver terminal failures through the subscriber.
Reload generation invalidates memoized source fingerprints and refreshes their
content hashes. Material generated requests verify their expected environment
fingerprint against immutable captured bytes before output lookup, including
caller-supplied artifacts; changed dependencies cannot compile under an old
material identity. Shader and Metal library builds retry a rejected typed cache
hit once with cache queries disabled when local building is allowed and the build
owner is active. A failed retry completes with the rebuild diagnostic. Cache writes
require successful output. Source preparation, retained output caching, Cook input
capture and shared-build adaptation are separate private components within
ShaderBuild; Slang remains the compiler backend. Test cache reset reuses service
initialization while retaining the resident, thread-affine compiler pool.

Global and Material Shader owners publish complete typed sets atomically.
Consumers use the published set for binding. Accepted Material program
installation remains a separate owner transaction.

DurinEditor and Cook-capable tools select ShaderBuild. Its resident
`IShaderBuildModule` is the independent live-build backend; module absence is an explicit
authored failure. Like MeshBuilder and TextureCompressor, it does not support runtime
unloading. Consumers drain their work before normal module shutdown releases
compiler and Shader-data state. The module owns a private `FShaderBuilder`;
its instance contains compiler/cache state and is also passed to cooked-library
production. Tests construct independent builders without replacing module state.
Engine compilation entry points invoke the backend through the shared manager.
Engine selects ShaderBuild as an optional private dependency, so Engine shutdown
closes admission and drains manager work before ShaderBuild destroys compiler/cache
state. The backend closes and joins its own requests independently. Test service
reset advances the existing Shader reload generation, invalidating prepared CPU
outputs without depending on Engine. Neither RenderCore nor ShaderBuild depends
on Engine.
RenderCore has no Slang or
DerivedDataCache dependency, and DurinGame selects neither ShaderBuild nor DDC.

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

`DSLB` schema 22 targets one platform and profile. Its sorted directory maps
runtime requests to logical shader records and a separate resource table.
Each distinct `CodeHash` addresses one
binary shared by global, feature and material stages. Material packages carry
their own map metadata including per-entry binding content v1. Registered
parameter signature v4 includes the logical parameter type. Rebuild packages
and libraries together after changing the physical interface codec. Incremental Cook verifies and carries forward the binary
of each referenced hit. A missing or corrupt stage invalidates that hit.

Open validates the header, directory digest, ranges, alignment and required
request membership. Loading a map validates its metadata and checks that each
referenced stage exists. An authored `FShaderMapResource_InlineCode` holds its
immutable bytes. A cooked `FShaderMapResource_SharedCode` pins the open library
and reads a stage on the first unresolved device request. The read verifies its
digest and releases the buffer after synchronous RHI creation. Concurrent cold
lookups can read the same stage. Publication retains one device object per slot.
The directory retains no payloads. Typed shaders and device creation share
immutable metadata independently of bytecode.

At RHI exit the Engine module clears resident material maps and releases
global shader resources after the rendering thread has stopped. A test that
runs several Cooked sessions in one process must start the Engine module so
its shutdown handler runs between sessions. Each live shared resource pins
its original library until its last owner releases it.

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
schema identity. Registered compile requests key the signature by entry point
and frequency. Explicit zero signatures and signatures without a matching
entry fail before cache lookup. DSLB v22 stores binding content v1 followed
by DSHD v16 resource metadata. The ordinary and global inventory selects
permutation zero without a VF. Each logical record stores its registered type
name, resource index, layout signature, ordered member ranks, host kinds,
descriptor addresses and array extents. Records follow canonical type-name
order. The resource table has its own count and sorts by frequency, source
entry and full device identity. Encoding remaps the references. Multiple
owners can share one table slot. All entries must cover the referenced physical
descriptors exactly, including entries with zero layout identity and no members.
The payload digest covers both parts. Rebuild earlier libraries even
when shader types and entry names are unchanged. The compile algorithm revision is 8.

DSHD and DSLB omit the producer version word. DSLB uses a 108-byte
header; older payloads and libraries require recook. Algorithm or compiler upgrades invalidate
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

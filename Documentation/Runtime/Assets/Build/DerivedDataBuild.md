# Derived Data Build Protocol

Summary: Define the local build service, immutable request inputs, canonical actions, structured completion, and optional cache persistence for authored derived data.

Modules: DerivedDataCache, Engine, ShaderBuild

Last reviewed: 2026-12-31

## Ownership

[TargetPlatform](TargetPlatforms.md) resolves immutable tool capabilities before
family execution. It owns no DDC function, action, session, scheduler or cache.
Families bind only relevant resolved settings to their existing identities;
moving target enums to Core does not change canonical action bytes. Material
translation and Shader compilation remain separate products. Physics capture
retains an explicit payload target; only the existing Win64 collision
representation is supported. Cook preparation consumes these family services
before serialization and keeps package publication outside DDC.

`DerivedDataCache` owns the process-wide production `IBuild`, function registry,
immutable definitions/actions/inputs/outputs, build sessions, execution,
and the backend-neutral structured-record cache. The cache boundary accepts and
returns `FCacheRecord`; serialization, compression, integrity validation, and
private byte storage remain below it. The module depends only on Core. The
service adds no worker pool, remote execution, transitive graph, generic
single-flight, or publication policy. Sessions accept an `IBuildScheduler`;
the inline adapter executes on the caller, while the task adapter borrows
the running Core task system. Neither adapter acquires asset memory reservations.

Engine implements the Texture2D, TextureCube, VolumeTexture, StaticMesh render,
and physics collision build functions. TextureCompressor
and MeshBuilder publish their Engine adapter factories for the duration of module
startup through shutdown. Physics publishes a static factory in the
process-resident Engine code so standalone native clients can build without
starting an editor host. ShaderBuild owns the Shader compilation and Metal
library build functions.
Each family owns typed assembly, business-error translation, admission policy,
reservations, object mutation and publication. DDC schedules admitted builds
and tracks work through completion. TextureCompressor and MeshBuilder remain
pure recipe modules.

Texture, StaticMesh and physics each configure a DDC `FBuildSessionFactory`
with family product limits. Factories share the module cache and `GetBuild()`
registry by default. Resetting a factory replaces its cache for future sessions.
Existing sessions retain their cache. Asset managers drain request owners before module unload.

ShaderBuild owns Slang state, shader job sharing and in-memory result reuse.
It registers shader and Metal library functions on an isolated build service.
Engine discards superseded shader results. ShaderBuild drains
outstanding requests before releasing compiler resources.

## Definitions, actions, and identity

`FBuildDefinition` contains a function name, sorted constants, and named opaque
source references. It contains neither live objects nor a cache key.
`FBuildAction` binds the registered descriptor and resolved semantic input
identities. Its canonical bytes determine the XXH3-128 cache key.

The common Action encoding writes two GUIDs. `BuildSystemVersion` identifies
the common Action encoding and Build protocol. `FunctionVersion` combines a
stable function-name hash with the descriptor's numeric recipe revision. A
recipe revision changes that function's keys, while a new protocol GUID changes
every Action key. Constants and output schema versions remain independent.

Callers construct definition, input, and output builders directly.
`FBuildInputs::FromInputs` also accepts an owned table of materialized inputs.
`IBuild` provides function registration, action preparation, and session creation.
`IBuild::CreateAction` binds a definition and resolved input identities to the
current registered function without submitting work. Definition-based session
requests use the same preparation with the function bound at submission.
Definition, action, and output builders validate and canonicalize their tables
when freezing them.
Constants retain typed bool, uint64, float, string, and XXH3-128 overloads.

The descriptor records function/version, constants schema, output type/schema,
and bucket. Engine resource families use stable, flat bucket names: `Texture2D`,
`TextureCube`, `VolumeTexture`, `StaticMesh`, `StaticMeshCollision`, and `Shader`.
Individual assets, build parameters and versions are represented by action keys.
Renaming a bucket invalidates prior cache lookups; old cache directories are not
automatically migrated or removed. Constants are named bool, uint64, float, string,
or XXH3-128 values.
Input references record a name, semantic content identity, identity
scheme/version, and representation/version. Source paths, object addresses,
cancellation, scheduling, persistence policy, and compression do not enter
identity.

Action encoding uses explicit little-endian widths, length-prefixed strings,
constant tags, and sorted names. Negative float zero is normalized; non-finite
floats, zero versions/hashes, invalid names, duplicates, and excessive tables
are rejected. The replacement of the numeric Action encoding version with
version GUIDs makes previous Action keys cold misses. Authored data and Cook
payload formats retain their own versioning.

## Request inputs and resolution

`FBuildInputsBuilder` collects already materialized immutable inputs. It retains
neither a resolver nor a deferred failure result. `FBuildSession::Build` accepts
the resulting value beside a definition or action.

A session may retain an `IBuildInputResolver` with immutable captured state.
`ResolveInputMeta` resolves identities before action preparation; `ResolveInputData`
materializes named blocks only after a miss when local build is allowed. Both
receive the caller's `IRequestOwner` and a move-only completion callback carrying
inputs and `EStatus`. They complete once, inline or through owner-tracked work.
Resolved data must match the frozen identities and must never substitute a live
asset or import file for captured state. Engine and ShaderBuild create captured
resolver sessions while reusing the persistent service, scheduler and cache.
Explicit materialized `FBuildInputs` may be supplied alongside a session resolver.

Creating immutable `FBuildInputs` orders the inputs and their value tables by name.
Before producer invocation, DDC checks that read-only table for invalid or
duplicate identifiers, verifies exact identities, and enforces metadata, value,
and byte limits. `FBuildContext` borrows the action and materialized
inputs and exposes cooperative cancellation. Asset compilation owners retain
memory estimation, admission and reservations; producer context has no request
working-set budget. Storage bounds manifest parsing and blob decoding.
`IBuildFunction::Build` returns `void`; it reads only through
`FBuildContext` and publishes values, Compact Binary metadata, notes, warnings,
deterministic errors, and transient logs into the context-owned output builder.
Family encoders receive an append-only `FBuildOutputWriter` borrowed from the
context. The execution owner freezes one output after the producer returns.
Notes and warnings may be cached. Error messages and transient logs prevent
storage. DDC checks schema, hashes, ordering, and byte bounds. The texture,
render mesh, and collision build sessions prepare the frozen output before
storage and retain the checked layout for assembly, just as on a cache hit.

Inputs retain names because they describe producer-facing captured blocks.
Outputs use `FValueId`, a stable 12-byte identity derived from a name or hash.
`MakeIndexed` reserves the final 24 bits for indices `0..0x00ffffff`. Production
families derive every output ID from a fixed family base and index; persisted
records contain no debug-name dependency. `FValue` owns raw XXH3-128, raw size,
and optional immutable data. A default value has no data; a constructed empty
payload has data even though its size is zero. `RemoveData` retains hash and size
as a descriptor-only reference. `FBuildOutputBuilder` and `FCacheRecordBuilder`
insert values in ID order and reject duplicate or null IDs. Adding an `FValue`
preserves its residency, hash, and size. Buffer overloads compute the hash once.
Persisted decode compares that hash with the value descriptor. `FBuildOutput` records logical byte counts when frozen.
`CheckLimits` compares counts and sizes without walking the tables again.
Every value descriptor contributes its raw size, including repeated content
and unrequested references. Metadata uses unnamed CB object sizes.
Cache Put requires all values to be resident.
Metadata is keyed by `FValueId`. `MakeBuildMetadata` copies a byte view into
an immutable CB object. Build requires UTF-8 without embedded nulls for
cached message text, log text and log categories. `FBuildOutput::Save`
rejects invalid UTF-8 and `FBuildOutput::Load` treats malformed diagnostics
as corrupt. Producer-specific metadata retains its own text and numeric
rules. When reading shader compiler diagnostics from metadata, ShaderBuild
uses an empty string for a field containing invalid UTF-8 or embedded nulls.
Diagnostics and metadata entries share one CB object with nested arrays. Each diagnostic requires a string `Text`
that may be empty and a `Severity` in the corresponding enum range. Zero
denotes a note for messages and display level for logs.
On a cache hit, `FBuildOutput::Load` checks
the Build schema and metadata IDs, then retains each nested `Object` directly
from the validated Compact Binary storage. The objects remain valid after
the cache record is released. `FindMeta` returns a pointer borrowed from the
output, or null if absent. `GetBuildMetadataPayload` returns a shared binary
buffer that can outlive the output.
Producers write assembly metadata fields in deterministic order for persistence. `AddObservation` records
optional bounded CB measurements in a separate table returned by
`GetObservations`; they do not enter cache records, manifests, action identity,
or warm output assembly. IDs use a separate key space, with at most 128 objects
and 1 MiB of unnamed CB object bytes by default; output total-byte limits still apply.
Transient diagnostic logs retain their separate non-cacheable contract.
Texture2D metadata exposes `Platform`, `Profile`, stable `Format`, and a `Mips`
array of `Width`, `Height`, `RowPitch`, and raw `Size`. Full and selected mip
consumers validate these fields directly without unpacking a binary wrapper.
Other families keep bounded binary metadata where assembly consumes its whole
typed product.

| Producer | Request input | Identity-specific fields |
| --- | --- | --- |
| Texture2D | Torn-off `FTextureSource`; shared mip blocks materialize after a miss | Usage, resolved sRGB, quality, alpha policy, maximum resolution, target/profile |
| TextureCube | Six faces or one RGBA8 or RGBA32F panorama | Layout, source format, output mode, sRGB, builder identity, dimension/exposure, target/profile |
| VolumeTexture | Torn-off volume source; voxel view materializes after a miss | Shape, format/filter, source schema, target/profile |
| StaticMesh render | Captured authored bulk and reconciliation metadata | Source/reconciliation identities, slot count, producer/output versions, target |
| Physics collision | Owned positions/indices captured before the request | Source mode, weld settings, producer/output versions, target |
| Shader | Metadata-bound immutable source closure | Portable variant, environment, file contents, macros, ordered entries/stages |

A valid warm hit does not invoke request payload resolution or a producer.
Cold output retains recipe allocations without a required encode/decode round
trip. Typed assembly and publication remain owner-controlled.

## Policy and cache behavior

`FBuildPolicy` contains a uniform `EBuildPolicy` bitmask using the supported
UE semantics: `BuildLocal`, `CacheQuery`, and `CacheStoreOnBuild`, with `Build`,
`CacheStore`, `Cache`, and `Default` combinations. Default queries the cache,
builds locally on a miss, and stores successful output. `Build | CacheStore`
forces production by omitting `CacheQuery`; there is no separate force flag.
`CacheQuery` never runs a producer. Unsupported policy bits fail admission through
the normal error completion. Remote builds, cache promotion, policy keep-alive and
per-value overrides are not exposed until supported by the implementation.

`FBuildServiceOptions::BuildLimits` supplies default product limits.
`FBuildSessionOptions::BuildLimits` can override them when creating a session,
independently of policy and action identity. `FBuildInputLimits` contains only
input byte, metadata, and value-count ceilings; output validation uses
`FBuildOutputLimits`. The same product limits apply to local outputs and
cache hits. Configured table counts and byte limits replace the defaults.
Saving to a cache record adds no second product check. Storage independently
bounds the manifest and the distinct payloads decoded by a read.
Successful completion always returns its validated output. Compression and
encoding are cache implementation details, not build service or request policy.
Tests may replace the complete structured cache interface for deterministic
miss, hit, corruption, and store behavior.

The private synchronous backend returns `expected<optional<FCacheRecord>, FCacheError>`;
the public cache interface completes requests through status-bearing responses.
An empty optional is a normal miss and emits no diagnostic. Backend failure is a
real error and is never labeled corruption. When policy allows local build, a
miss, rejected record, or cache infrastructure failure falls through once to
resolution/build. A full query requires a matching key, resident values and the
action's output schema and version. A valid hit with an error diagnostic completes
with `CacheQueryHit` and `EStatus::Error` without local execution. For successful
products a session may supply a thread-safe `ValidateOutput` callback.
It receives the action, the immutable output, and its source. An empty diagnostic
accepts the output. Texture checks target and mip layout, StaticMesh checks
geometry and material slot count, and physics checks the collision mode and
arrays. Shader and Metal producers validate their own local products and use
the callback for hits only.

A rejected cache hit follows the miss path on the same job without another
query or metadata resolution. The original policy controls local execution
and storage. A cache-only request fails on rejection. A rejected local output
terminates the job with the diagnostic before any cache write, including
when the request has disabled storage. Cancellation, validation exceptions
and request-specific budget failures are terminal. Only accepted hits set
`CacheQueryHit`. The owner tracks one terminal completion.

Each asset request allocates one layout shared by validation and completion.
On rejection, validation clears the layout before a local retry so the job
releases stale buffers and descriptors. Only successful completions expose
the layout, as read-only data alongside the immutable output. Texture layouts
borrow the value table from that output. They store one descriptor per mip
level and a checked index per face and level. The largest supported dimension
bounds the in-memory level count. Cube value IDs retain the serialized stride
of 32 even when fewer levels are present.
Consumers check terminal status before using any prepared data.
The cache validates and decodes persisted bytes before
returning a record. Cache-query failures are logged by DDC before the build falls
back; their internal reason is not returned as completion data.

`FBuildOutput::Save` creates a keyed record with shared immutable values.
`FBuildOutput::Load` reads its build format marker, output schema and version,
metadata and diagnostics. It visits each object once, matching fields by
name in any order. The first occurrence wins, as in `Find()`. Unknown fields
in the root, metadata entries and diagnostics are ignored. Both arrays are
required even when empty. A diagnostic with a `Category` must be a valid
log. Only Build interprets these fields. Explicit conversion
can carry messages and logs. Observations stay local. The session skips automatic
storage for errors and logs, and preserves local success when saving or storing fails.

Full and selective queries use the same `FBuildOutput`. The synchronous
`QueryBuildCacheRecord` requires data for selected IDs. Other values can retain
only their hash and size. Callers use `HasData()` to distinguish those references
from resident empty buffers.

The [cache storage contract](DerivedDataCacheStorage.md) owns the CB
manifest, versioned attachment identities, full/metadata/selected queries,
format bounds, integrity checks on reads, and atomic publication.
Build sessions retain complete-output validation and local-result preservation.

An output containing an error message discards its values, completes with
`EStatus::Error`, and is not persisted. The next request for the same action
queries the cache and can build again. Infrastructure failures and cancellation
are never cached as build results.

## Completion and failure

The completion callback receives `FBuildCompleteParams` with `CacheKey`,
`Output`, `BuildStatus` and `Status`. Check `Status` before using the product.

- `EStatus::Ok` supplies the validated product.
- `EStatus::Error` supplies diagnostic output. A failure before production,
  a rejected local product or a failed freeze yields a bounded error log.
- `EStatus::Canceled` takes precedence over success or failure. Cancellation
  before freeze adds an error log. After freeze the session delivers the existing
  output unchanged, including any values and metadata. A canceled store can
  therefore return a complete local output. Its presence does not authorize use.

Families interpret deterministic messages and structured observations.
Message and log text is for display. Typed assemblers validate successful
outputs at their trust boundary.

`BuildStatus` records a submitted cache query (`CacheQuery`), a validated cache
hit (`CacheQueryHit`), local execution, a submitted cache store (`CacheStore`),
and a successful store response (`CacheStoreHit`).
`EStatus` independently records overall success, failure, or cancellation.
Optional observations live only in the returned cold output.

Deterministic producer errors are bounded output messages. Non-deterministic
producer logs have their own category, severity, and text and make the output
non-cacheable. `FailExecution` appends an error log to the current builder.
Freezing an output with errors clears product values and retains metadata,
observations and earlier diagnostics. Only input-determined failures use
`AddError`. Cache and input infrastructure failures are logged by their owners.

Cancellation is a distinct terminal status, controlled through `IRequestOwner`.
Request options contain no cancellation token or predicate. Build stages observe
the caller owner cancellation state directly; canceling one owner does not affect
requests submitted through another owner. Resolvers receive `IRequestOwner&`,
and build contexts query that same owner through `IsCanceled()`. Cancellation is execution state and never
becomes a deterministic producer error or cache entry. The asynchronous asset
layer withdraws demand and decides whether to accept completed products. Accepted
DDC requests may finish and persist reusable output even when the asset consumer
has canceled. Explicit DDC owner cancellation is synchronous and includes callback
completion; it must run outside that owner's callbacks and held manager locks.

`FBuildSession::Build` takes an explicit `IRequestOwner` and returns void. Every
request invokes its completion exactly once, including missing functions, invalid
inputs, or dispatch rejection. These failures become
`EStatus::Error` completions with bounded diagnostic text. Scheduler admission
errors stay inside dispatch; registration validates function configuration.
Session creation returns a session handle directly and has no admission-result wrapper. An empty completion callback is accepted and normalized to a no-op.

## Sessions and lifecycle

`GetBuild()` discovers `IBuildFunctionFactory` providers through
`IModularFeatures` and tracks registration changes on the module-control
thread. A function name has one active provider. Duplicate names are rejected.
Only the registered provider can withdraw its entry. A rejected provider must
register again after the name becomes available.

`CreateBuild()` owns an isolated registry populated through explicit
registration. Sessions share their service's live registry. Each submission
binds one function and its validated descriptor before scheduling any work.
Later registrations and withdrawals affect subsequent submissions, including
those made through existing sessions. A submitted action must match the bound
descriptor and build system version. A job keeps its function through cache
lookup, fallback and completion. Before unloading code, drain jobs that use it.

Each build system provides default configuration and a default cache.
A session may override the product limits and cache through `FBuildSessionOptions`.
`FBuildSession::Build` uses the UE parameter order: definition or action, optional
inputs, policy, request owner, and a move-only completion callback. Resolver and
resource limits are fixed by session/service configuration; there is no per-request
configuration or separate failure result.
One job owns the callback, the pending step and a single completion result.
The job accumulates execution flags as it submits work. The accepted output
stays in that result while a store is pending, including when scheduling the
store fails.

Each build service shares its default `IBuildScheduler` across sessions. For each submission,
`BeginJob(Job, Owner)` creates one `IBuildJobSchedule`. Its hooks govern input metadata,
action key preparation or validation, cache query, optional hit validation,
missing input data, local execution and cache store. A warm hit skips input data
resolution and local execution.
Each phase hands control to one successor. A scheduler calls `Job.StepExecution()`
or `Job.SetError()` once. Resolver and cache callbacks resume the job on their
calling thread. Deferred work retains the job and participates in the request
owner. Inline execution can finish the job before the scheduling hook returns.
The completion callback runs before `EndJob()`. Every schedule returned by
`BeginJob()` receives one `EndJob()`, including on failure and cancellation.
The default task scheduler dispatches key preparation, metadata, hit validation, payload resolution and local
execution to Core workers. Cache query and store submit directly to the configured cache.
The inline scheduler advances all phases on the calling thread.
Cache operations use their request owner for cancellation and waiting.
Before Core starts
or after it stops, the standard scheduler executes inline without starting or
stopping Core. Asset producers explicitly nest their operation completion when parent completion must include it.

All sessions use one ResolveMeta, Prepare, CacheGet, ResolveData, BuildLocal,
CachePut, Complete pipeline. Action preparation runs once; local execution receives
the prepared action and resolved inputs. Local production runs on the selected
producer scheduler; warm hits skip data resolution and local production.

`CreateSession` accepts a name, input resolver and optional producer scheduler.
`GetName` exposes the immutable session identity. Cache dispatch is configured by
the cache implementation. Sessions use the build system's shared default cache
or an explicitly supplied `ICache`. Asset families specify product limits.
DDC selects the shared cache I/O pool independently of the session's producer scheduler and the task scheduler lifecycle.
This two-worker pool is separate from the file backend so a cache miss can synchronously resolve package-backed source data.
A worker or any thread calling `Wait` can claim queued I/O and run its callback.
`Cancel` uses the same path after marking the owner canceled. Pending operations
skip the backend and deliver `Canceled`. If a worker already claimed the request,
the owner waits through completion. Queue abandonment uses the same execution path.
Injected `ICache` implementations are consumed through their public Get/Put
contract. Synchronous callers submit through the same build pipeline and wait
on their request owner.
Sessions are move-only resource handles, not request owners. Releasing a session
or build service does not cancel admitted work. The request retains its function,
resolver, scheduler and cache until completion. Asset managers drain their requests
and ShaderBuild joins its DDC work before releasing module services. There are no
Session/IBuild Close or Drain APIs, request tables, or admission counters.

Public `ICache::Get` and `Put` accept batches, an owner, and a completion callback,
and return void. Every item receives one `FCacheGetResponse` or `FCachePutResponse`,
including canceled items. Both responses carry the request name, user data,
record and `EStatus`. Read the key from `Record.GetKey()`. A successful Put
returns the effective record. A miss returns an error with a key-bearing
record that contains no requested data. Callers use Status to determine availability. Backend errors,
query statistics, and dispatch handles stay private. Empty batches do no work.
Completion order need not match input order, and callbacks may run inline.
The default cache copies each batch before dispatch. One owner request runs
the batch with one move-only callback. The callback can release the original
array on its first invocation. Cancellation skips remaining backend calls and
returns `EStatus::Canceled` for each remaining item.
Captured cancellation and callback state must
remain valid until the request owner drains. Callers stop submitting before owner
destruction. Build and Cache accept the same `IRequestOwner`. An owner retains mutable priority, cancels current/future work,
and waits through callbacks and request-buffer/callable release. Callbacks must not
wait on or synchronously cancel their own owner.

`FRequestBarrier` keeps the owner pending while a submission or completion callback
can register requests. `Wait` and `Cancel` visit active requests outside the owner
lock. When only barriers remain, they wait for the last barrier to leave and check
again for requests. Neither operation may run on a thread holding a barrier for
that owner.

`SetPriority` snapshots active requests and forwards the new value once to each
outside the owner lock. Concurrent changes can reach an individual request in
a different order. A priority barrier also replays changes to newly registered
requests until the owner priority is stable. Queued cache work can change
priority. Core tasks launched through `LaunchTask` use their submission priority.

The cache submits accepted requests directly to the shared DDC I/O pool.
The pool schedules work by owner priority and handles priority changes.
Producers control the volume of outstanding work. The queue retains batch
data until completion without reserving bytes or limiting the item count.
Storage bounds file reads and decoded payloads.
Each batch keeps its backend alive until completion.
Releasing the cache, including inside a callback, leaves accepted requests with
their owners. DDC drains its shared I/O pool at module shutdown. Cooperative cancellation
cannot interrupt an already running filesystem or Zstd call. Put checks between
values and before manifest publication; canceled replacements preserve the old
manifest and may leave orphan blobs. A final atomic write already
started may finish after cancellation.

Scheduled builds prepare action identity, submit a full async Get, and release
the Worker task. A usable full hit completes directly; misses/rejections resume
resolution and production on the captured producer scheduler. Metadata description
runs once, full output conversion remains mandatory, and owner priority and product limits are
preserved across continuations. A cache hit completes after validation. A local build
completes after the store response or immediately when no store is required.
Error outputs skip Put. Store failures preserve a successful local output.
Cancellation changes the completion status to `Canceled` and retains any frozen
output. A store already committed can still serve later queries.
There is no early-result notification or separate result-ready state.

The completion callback runs exactly once. Its return is not owner completion:
Owner Wait includes completion callbacks and release of their business captures
and cache request buffers. The caller owner is the cancellation and waiting boundary for admitted
work. Public Wait and Cancel return void and reject self-waits. Inline execution
may complete before Build returns. Private wait handles use Core helping.
Callbacks have no fixed thread affinity. Infrastructure failures after action
preparation retain the known key; deterministic messages and cache diagnostics
preserve their existing format. Materialized inputs are released after local
production; the session resolver remains available through build completion.

Callbacks run without session locks. Callback exceptions cannot break accounting.

`IRequest` exposes intrusive `AddRef`/`Release`, `Cancel`, `Wait` and priority
updates. `IRequestOwner` registers raw request pointers through `Begin` and returns
the retained `TRefCountPtr<IRequest>` through `End`. Its callback overload begins a
barrier, ends tracking, invokes the callback while retaining the request, then
releases the barrier. Barrier counters remain private; there is no separate
nonblocking owner-cancellation interface. A submission barrier covers callbacks
for requests rejected before registration.

`FRequestOwner` is a movable, noncopyable RAII facade, with conversions to
`IRequestOwner&` and `IRequest*`. It supplies cancellation, `Wait`, `Poll`, priority
updates and `LaunchTask`. Destruction cancels and waits unless `KeepAlive` was
called. KeepAlive leaves requests and barriers owning the internal state after the
facade is destroyed. Destroying or synchronously waiting on an owner from one of
its callbacks is rejected. Requests and barriers retain the internal state,
independently of the facade lifetime.

`FRequestOwner` takes only priority, as in UE. Detached Cook operations own their
CPU cancellation token and DDC request owner for the entire operation. Family
adapters borrow that owner for asynchronous session submission and cooperative
waiting; mesh collision builds borrow the same owner as mesh render preparation.
Asset cancellation signals the lightweight token and rejects result installation.
The package preparation remains pending until canceled tasks retire; teardown
waits for the worker, which drains submitted DDC requests before returning.
Standalone synchronous calls create a local owner. `FRequestOwner::Cancel` follows
UE semantics: cancel registered requests and wait for their callbacks and barriers.
It does not forcibly interrupt accepted native task bodies.

Owner completion means it has no active requests or barriers. Public
`IRequestOwner::LaunchTask` uses a native task request and a publication event:
Begin precedes execution, and the body calls End with the callback. Cancel waits
for that task; it does not execute an alternate cancellation body. Native waits
may help execute queued work. There is no retirement subscription or idle observer.
Each cache batch registers once with its owner and forwards priority
changes to the queued work. ShaderBuild delivers results directly to registered Engine jobs.
The last result makes its batch eligible for finalization and wakes manager waiters.

The job validates a supplied action in place or prepares one from a definition.
It retains the action and inputs through cache-hit validation so a rejected hit
can fall back to local execution. It releases the definition, action and inputs
before scheduling persistence or delivering completion. The store stage converts
the accepted output to a record using the key in the completion result.
Continuations are submitted before the End callback barrier is released. Requests and barriers retain
the private concrete owner independently of its facade; implementations consuming
`IRequestOwner&` do not cast it to that concrete type. Begin requires a barrier
for registration after the first request, matching UE.

`FBuildSession::Build` takes a definition/action, optional inputs, policy, owner and
move-only callback, and returns void. Service build budgets are configured through
`FBuildServiceOptions::BuildLimits`. Internal family session profiles capture their
resolver and limits before Build; the public Build call carries no request options.
The session resolver remains available through build completion. Captured inputs
may be supplied alongside a session resolver. Asset managers own memory reservations.
Synchronous consumers receive one completion. Async consumers receive it through their callback.
Product validation and assembly may still return domain-specific errors.

DDC admission does not capture a Core scope or allocate per-request scope anchors.
Engine asset producers use `FRequestOwner` directly. Producer task completion
establishes that no further submissions can occur; owner `Poll()` then confirms
completion of its registered requests and barriers.
`Wait()` joins the same registered-request and callback boundary.
Dispatch publication keeps an owner barrier until its scheduler has returned
and published the task request handle, even if its body completed synchronously. Owner polling
alone cannot close a producer that may still submit another inline request.
Queued requests need no Core worker admission slot, and callback-generated stages
remain admissible while requests are active. Owners allocate no Core completion event;
undispatched asset records therefore do not retain Core shutdown. Requests retain
internal owner state rather than the facade; facade destruction cancels and joins
its work. Asset managers drain producers and their owners before Core shutdown.

Task completion does not forward cancellation. Mesh, texture and physics managers
withdraw demand, retain accepted work through retirement, and discard canceled
products. Engine skips unsubmitted stages of canceled material maps and discards
obsolete results. Shared shader work can serve other maps. Internal batch
cancellation affects only that batch. Explicit DDC cancellation is scoped to the
request owner. LaunchTask reads current owner priority and uses the process scheduler lifetime.
Schedulers and DDC callbacks must progress without GameThread pumping. Native
dispatch handles are private. The per-job scheduling protocol is public;
public session configuration selects only the producer scheduler. Tests that require inline callbacks or manual queue progress explicitly inject a dispatcher through `CreateCacheWithScheduler`.
Managers drain DDC before Core scheduler shutdown.

Inline dispatch supports callback reentry. Nested inline builds complete
before the enclosing callback returns. Private operation wait handles cover only their own operations.
Waiting on another request is not rejected solely because it shares the cache.
Self-waits and draining a cache that includes the current callback remain rejected.
Shader callbacks record results without waiting on the DDC owner.

Request owners cancel and join accepted builds through registered request completion
and callback exit. Session release does not cancel requests.

Texture2D and TextureCube compilation owners submit through task-scheduled sessions.
They release their dispatch worker immediately and retain a build request owner
until callback completion, then apply its detached result on GameThread. Owner
priority follows the request; concurrency and estimated memory stay reserved
across asynchronous stages. See [Asset Compilation](AssetCompilation.md#initial-compiling-managers).
Engine translates the material graph and submits stages. ShaderBuild prepares
sources and submits generated requests through the task-scheduled build pipeline.
The shader compiling manager tracks pending stages and assembles finished maps
on the game thread.
Engine asset families and ShaderBuild use the same session configuration for
synchronous and asynchronous work, binding the captured resolver on creation.
Synchronous callers wait for their own results even when submission returns
before completion. Captured input description runs inside the accepted request.
Producer scheduling adds no second asset reservation. These synchronous wrappers
retain their existing execution contract: scheduling continuations back onto an
already occupied asset worker can nest unrelated asset tasks and violate their
mailbox/barrier protocol. Task-scheduled build sessions release producer workers
while cache work runs on the shared DDC I/O pool. Further family migrations require the same
asynchronous bridge at their asset-compilation owner boundary.
Engine family wrappers submit through their factory and deliver failures through
one completion channel. Texture, mesh, physics, material and shader asynchronous
adapters return void. Synchronous adapters wait for the same completion.
The family translates diagnostics at its consumer boundary. Native fixtures
replace only `ICache` after draining requests. The replacement controls dispatch
while both synchronous and asynchronous sessions retain the production registry,
scheduler and family product limits. Reset releases the previous cache outside
the acquisition lock.

## Family boundaries

Native Cook class-schema versions describe object-family behavior, not DDC recipes. Unified
package preparation and source-only filtering preserve existing family action
projections, payload codecs and producer versions. The package publisher owns
CookState reuse identity separately through explicit serializer identity/version. Platform resolution supplies capabilities while the family boundary
validates its request profile.

Texture2D, TextureCube, and VolumeTexture share texture-owned submission
configuration for import, detached build, Cook, and platform-cache owner work
(including authored PostLoad and editor rebuilds). The texture product ceiling is 2 GiB.
Cube requests submit the source identity directly. Projection runs only on a cache miss.
All three async paths forward a single move-only completion to the texture
compilation manager. It checks cancellation before assembling CPU data, extracts
a failure diagnostic once, and posts one result. Only the game thread applies
a successful product after checking the owner and source identity. Cube and
Volume carry their detached data in the apply operation. Texture2D retains its
source settings and application context checks.

Completion supplies the cache key and hit fact. Recipe timing stays inside
producer-local qualification paths. The shared-output schemas use fixed indexed value IDs and Compact Binary
metadata; package/Cook serialization is unchanged.

TextureCompressor family entrypoints validate recipe values and select output formats.
Internally, `TextureMipBuilder` generates and compresses the shared 2D/LDR Cube
mip chain, `TextureCubeBuilder` owns panorama projection and HDR Cube filtering,
and `VolumeTextureMipGenerator` generates uncompressed three-axis mips. The
family entrypoint files are `Texture2DBuildOperations`, `TextureCubeBuildOperations`,
and `VolumeTextureBuildOperations`; `TextureBCEncoder` owns BC block encoding.
Naming follows the [UE texture compressor interface](https://dev.epicgames.com/documentation/unreal-engine/API/Developer/TextureCompressor/ITextureCompressorModule):
`BuildTextureMips` includes mip generation and compression, `GenerateMipChain`
generates uncompressed Volume mips, and `CompressTextureMip` encodes one BC mip.
`ITextureCompressorModule::GetBuildVersion(ETextureBuildKind)` returns an opaque
nonzero `uint64` identity for each of Texture2D, TextureCube, and VolumeTexture.
Identities are immutable for the editor lifetime and compared only for equality.
Private recipe revisions and stable implementation identifiers are canonically
encoded and hashed with XXH3-64. Texture2D and Cube additionally include shared
color/mip revisions, GLM version, and the managed bc7enc/rgbcx source revision;
Cube includes its private projection revision. Volume remains independent of
BC encoder revisions. Future output-affecting dependencies belong in the relevant
composition, not in Engine's public payload contract.

Engine records the identity as a `BuilderVersion` action constant and checks it
against the active module before invoking any recipe. Each Engine adapter has
an independent function version (3 for 2D and Cube, 2 for Volume). Constants schemas
are 2 for 2D, 4 for Cube, and 2 for Volume. Shared-output schemas are 3 for 2D
and 2 for Cube/Volume. Cook recipe
dependencies include the builder identity, adapter function/constants versions,
shared-output schema, and payload schema. Algorithms and adapters independently
invalidate DDC/Cook production identity. TXPL schema 3 removes the producer word. Older payload schemas require recook;
algorithm identity does not participate in payload admission.
PhysicsCore similarly owns `FCollisionCookedData::GetBuildVersion()` for the linked
collision cooker. Engine's collision adapter uses its own function version 2,
constants schema 2 and shared-output schema 2. A nonzero 64-bit `BuilderVersion`
constant carries the cooker identity and is checked before recipe decoding.
DCOL compatibility uses payload schema 3, independent of algorithm identity;
the producer word is absent and older payload schemas require recook. StaticMesh
Cook dependencies include the cooker identity, adapter schemas and DCOL schema.

HDR Cube and Volume builders return complete products through `std::expected`
with diagnostic strings, so failed candidates remain local. Cube panorama validation
borrows the request pixels and returns a diagnostic without producing an image. Family entrypoints share one target-support
predicate, while panorama limits and decoded image types come directly from
Engine's recipe contracts. The BC encoder header depends on output data and
forward declarations rather than the mip-builder interface.
Texture2D and LDR Cube share a resolved mip request and private BC encoding;
Cube selects one format for all six faces. A single RGBA8 source mip generates
the complete chain, while supplied chains remain intact. Shared mip recipes
return detached platform data and metrics only on success; their result and timing
types stay private to TextureCompressor. Compression tasks drain before borrowed
source storage is released. Cube recipes accept six RGBA8 faces or
one panorama. The resolver validates the payload hash and size against the
captured source. The build function checks its representation against the
definition. The compressor projects RGBA8 and tone-mapped float sources to
LDR faces before mip generation. HDR output requires a linear float panorama.
Cancellation stops projection and prevents publication of canceled products.

StaticMesh render and physics collision have separate definitions, actions, and
captured inputs. Within each family, synchronous and asynchronous callers share
submission and typed output consumption. Synchronous callers wait on their
request owner. StaticMesh Cook runs its synchronous builder adapter on a worker
after owner-thread capture. Package admission and teardown follow
[Cooking](Cooking.md#object-lifecycle-and-selection). The captured MeshBuilder
version defines the asynchronous render request. Owner callbacks retain detached
completions, and the GameThread pump dispatches render assembly and ray
preparation after build-owner completion. The physics compilation manager owns
collision assembly and publication. Collision validation retains immutable
blocks in an opaque snapshot. Conversion to native arrays runs during assembly
without repeating the geometry scan. Both mesh families defer native buffer
allocation until the assembly worker has its reservation.

ShaderBuild captures immutable dependency metadata into request inputs and owns
compiler single-flight, LRU, waiter cancellation, filesystem bounds, and
dependency-content verification.
Its nonzero opaque 64-bit build identity composes private producer revisions and
compiler dependencies. A named `BuilderVersion` constant is checked before recipe
decoding. The build function version tracks adapter behavior, the constants
schema tracks request encoding, and the output schema tracks the shared output
layout. The function descriptor and both ends of the `Options` codec use
`ShaderCompileConstantsSchemaVersion` for the request schema.
The output binds fixed entry IDs and Compact Binary metadata to the virtual shader
path. Cook production identity includes those versions, the library producer revision
and [DSHD/DSLB schemas](../../Rendering/Shaders/ShaderCache.md#compatibility).
Both codecs omit the producer version word, allowing algorithm upgrades
without rejecting compatible cooked data. ShaderBuild counts budget-admissible cache
candidates before typed validation and counts local compilations from completion
flags. It reuses the assembled shader on acceptance. Each Metal stage starts
with the original policy. A failed rebuild supplies the final diagnostic.

The Material compilation manager translates the captured graph in memory to
generate Shader requests. ShaderBuild caches the compiled stages. The Material
manager owns Material request coalescing, cancellation, and shader-map publication.
See the [material compile lifecycle](../../Rendering/Materials/MaterialSystem.md#compile-lifecycle).

Cache success never means an asset is current, applied, GPU-ready, or
physics-ready. Family freshness and object application checks remain authoritative;
textures serialize mutation against their active request, while other families
retain their own generation rules. Game uses cooked values and runtime codecs without authoring build
services. See [Asset Data Lifecycle](../Packages/AssetDataLifecycle.md),
[Asset Compilation](AssetCompilation.md), [Static Mesh Building](../Families/StaticMeshBuilding.md),
and [Shader Cache](../../Rendering/Shaders/ShaderCache.md).

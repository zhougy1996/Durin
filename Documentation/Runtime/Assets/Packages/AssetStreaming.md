# Asset Streaming

Summary: GameThread request ownership, batch results and completion over the shared asset loader.
Modules: Engine

Last reviewed: 2026-12-27

## Managers and requests

Include `Engine/StreamableManager.h`. `GetStreamableManager()` supplies the default
owner; explicitly owned `FStreamableManager` instances scope local features such
as thumbnail sessions. All instances reuse the same live registry, package
loader, coalesced reads, SCC completion and GC graph. A manager is not another
resident-package cache. Scene request handles transferred to Worlds use the
default manager so their lifetime continues past the scene operation.

`RequestAsyncLoad(FStreamableAsyncLoadParams)` accepts `TargetsToStream`,
`OnComplete`, `OnCancel`, `Priority`, `bManageActiveHandle` and `DebugName`.
Durin's `ExpectedClass` extension validates every selected object. A request
stores all its target slots on one handle. An `FSoftObjectPath` can identify a
package such as `/Game/Road`, a top-level asset such as `/Game/Road.Road`, or a
subobject. Requests can mix these paths in the same batch.
Construct an `FSoftObjectPath` from a package or top-level asset path before
passing it to `RequestSyncLoad` or `RequestAsyncLoad`. Streamable requests are
submitted through the manager and return a handle. Stalled start, download, JIT
and update options are absent until implemented.

Submission, observation, destruction and callbacks belong to GameThread.
Async requests always return a handle. Empty requests succeed with no targets,
and invalid targets leave null result slots. Ordinary errors and resident
hits complete through the pump. Public completion delegates are queued for a
later frame.
Guard or closed-runtime admission produces a terminal failed handle without
callbacks. Sync requests finish before returning and have no callback.

`FStreamableManager::CreateErrorHandle` returns an unmanaged, unregistered,
terminal canceled handle carrying its supplied `UnifiedError::FError`.
Its optional load parameters supply the debug name and target identities; supplied
targets have null object slots. It starts no load,
invokes no completion callback and does not report HasLoadCompleted. It can be created without a
live manager instance, following the role of UE's
[CreateErrorHandle](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FStreamableManager/CreateErrorHandle).

Managed handles are strongly owned by their manager until explicit release,
cancellation or manager destruction, including completed failed requests. Other requests are
tracked weakly. `GetOwningManager`
returns null for released or canceled handles, following UE 5.8.

Choose the ownership required by the caller before selecting a load API:

| Caller requirement | API and lifetime |
| --- | --- |
| Synchronous observation | `LoadObject<T>` / `LoadPackage`; null on failure, no new GC owner. |
| Structured synchronous failure | `LoadObject<T>` / `LoadPackage` with optional `OutError`; caller consumes the cause and retains the object separately if needed. |
| Independent feature or scene ownership | `FStreamableManager::RequestAsyncLoad` / `RequestSyncLoad`; keep the active handle until ownership is transferred or the feature ends. |
| Global primary/bundle policy | `DAssetManager::LoadPrimaryAsset(s)`; call `UnloadPrimaryAsset(s)` to remove manager ownership. Returning/releasing the observation handle does not unload this state. |
| Independent primary preload | `DAssetManager::PreloadPrimaryAssets`; keep its handle active. Primary Unload/ChangeBundleState does not withdraw this independent owner. |

Primary policy and no-work/null-handle behavior are defined by
[Primary Asset Management](PrimaryAssetManagement.md). A raw pointer obtained
from any handle remains an observation; retaining it after release needs an
actual native or reflected strong owner.

## Observation and retention

`HasLoadCompleted` observes finished object loading, including partial failure.
`WasCanceled` observes the cancellation state. A request canceled before loading
finishes is terminal with `HasLoadCompleted` false. Cancellation after loading
preserves completion history and any existing load error. `IsComplete` includes
cancellation.
`IsActive` means the handle has not been released or canceled, following UE 5.8;
a completed failed load remains active even with no loaded objects. Released
handles can observe assets that remain resident through another owner. Object completion says nothing
about compilation or render-resource readiness.

`GetRequestedAssets` and `GetLoadedAssets` preserve input ordering and duplicates.
Every target has a slot, including a package target whose result is the loaded
`DPackage`. Failed targets have null slots at completion.
Successful duplicate paths observe the same object. `GetLoadedAssets` appends
the slots to the caller's array. `GetLoadedAsset` selects the first slot, which
can be null. Use `GetPackage()` on a loaded object to find its package or
request the package path directly for independent package residency. Class validation,
subobject selection and redirects use ordinary loading. Each handle keeps the
first error it receives. A combination receives existing child errors in input
order when created and later errors as children report them. `GetError` can expose
that error before the combination finishes loading and preserves its original
context through nested combinations. Partial success keeps its successful objects
active.

`GetLoadedCount` reports completed and requested loads, including failed loads
and duplicate inputs. A package-only request counts as one load. Cancellation
preserves the count already completed and adds no error. `GetProgress` and
`GetLoadProgress` return the completed fraction while pending, or zero when there
are no requests. Once `HasLoadCompleted` is true, progress is one. Combined handles
keep their counts after detaching their children.

Each manager indexes its streamable items by object or package path. Each item
holds a strong reference to the loaded instance. Active requests hold counts on
entries for their selected objects and packages. A package target keeps the
package resident while independently unreferenced exports remain collectible.
`HasLoadCompleted` records request completion even if some exports are later
collected. A combined request acquires its own counts
from its manager, including when a child uses a different manager. `ReleaseHandle`
drops this request's counts and removes entries whose last owner released them.
Release takes effect at load completion, or immediately for a completed load,
following UE 5.8. A queued completion still runs and sees any assets that remain
resident. A callback that requires residency across GC must keep a strong owner
until it is done using the assets. Destruction, release, cancellation and successful package-load
publication likewise do not request collection merely because ownership changes.
After release, a completed handle resolves requested object and package
paths against resident content. A result can become null after collection,
or observe a newly loaded instance at the same path. Queries start no loads and
preserve completion counts and errors.
Editor Standalone flags retain individual objects independently of handles, as described in [Asset Residency](AssetResidency.md).

`CancelHandle` suppresses undelivered completion, records cancellation in the
handle state, immediately drops this consumer's retention and invokes its cancel
delegate at most once. Cancellation creates no request or target error.
Canceling an already released handle has no effect and preserves its result,
error and completion history, including when its former manager is destroyed.
It may be called in the queued-completion window. Moving callbacks out before
invocation permits reentrant submission/cancellation; a recursive pump is ignored.
Dropping caller references alone does not withdraw accepted work: explicitly
cancel when the feature no longer needs its callback.

## Composition and teardown

A combined handle becomes load-complete when its children are load-complete;
child public completion delegates may still be queued. Internal Engine policy
publication precedes parent notification; public delegates keep their own deferred
delivery.
The optional cancel delegate does not implicitly cancel shared children.
Child results refresh their parents directly. Child cancellation
queues affected parents for the pump so cancellation delegates run outside the
child's cancellation stack.

`CreateCombinedHandle` flattens children in child order and target order, retaining
child observations and its own copy of each successfully loaded object's/package's
GC ownership. It settles after every child reaches a terminal state. A canceled
child leaves a null result slot and successful peers stay retained. When every
child was canceled and there is no load error, the combined handle is canceled.
An existing load error remains observable alongside canceled children.
Null children fail the combination with InvalidPath. Empty combinations succeed.
Children may already be completed or released. A released child can contribute
currently resident results by path without starting any loads.

Canceling or releasing a combined parent detaches its back-links from children.
Shared children can remain active through another parent or a direct caller.
Canceling a batch withdraws all its pending slots from the shared loader.
A parent acquires existing child results on submission and captures
new results when children complete, before any child deferred release. When a
parent completes, it keeps its own results and GC roots and drops its child
handles. Queued child delegates keep their own handles until delivery.

Manager destruction invalidates owner links, detaches callbacks and cancels its
tracked requests; surviving handles remain safe observations with no dangling
manager pointer. Runtime shutdown closes admission, retires all managers' requests
and drains accepted reads before package resources retire. Callback cancellation
never stops backend work still needed by unrelated consumers.

## Pump and backend limits

EngineLoop passes the host frame to `ProcessAsyncLoadingForFrame`. Repeated
pumps for the same frame share one delay tick. Standalone tools and tests can
use `ProcessAsyncLoading`, which advances one delegate frame per pump.
Public completion delegates become eligible on the next frame, after the
job drops its interests. Shared executions and canceled reads still finishing
on a worker can hold their own leases beyond that point.
All entry points check [resident targets](AssetResidency.md#runtime-ownership)
and resolve redirects before scheduling reads. An asynchronous hit still
defers the public delegate. Pending requests and runnable roots compete by descending
priority. Equal priorities use FIFO order. A root goes to the back after
each event. Every eighth dispatch selects the oldest eligible turn across
priorities. A cold request waiting for capacity retains its queue position.
Other priority lanes can still join active roots or resolve resident hits.

Requests for the same resolved root share one application job across
managers and bare loads. A blocking request can complete the handles attached
to that root before returning. It does not pump pending requests, apply
unrelated jobs, advance the delegate frame or deliver public callbacks.
Requests still in the priority queue resolve normally on a later pump.

Each submitted target has a request ID. Resolved package paths share an
in-flight execution within the catalog revision, including during nested
loads while an outer job is applying. A weak table indexes these executions.
The execution owns the read, file lease and application failure. Published
packages and exports stay pinned while outstanding roots need them. The
last consumer cancels outstanding work. In-progress file operations can
finish before the next pump reaps them. Shutdown drains remaining workers.
A later retry gets a new execution.

The Core file I/O pool runs independently of the CPU task scheduler during
startup. Up to eight background roots share eight preparation slots.
Predictions can occupy the first six slots and background demand the first
seven. A blocking flush can use all eight. Background roots predict one level of
catalog dependencies as space allows. Its linker promotes actual imports
to demand and drops unused hints. A missed prediction can issue a new
worker read. A blocked read does not gate all summaries or ready siblings.

The pipeline charges each execution once across roots. Background admission
uses 256 MiB. Reserve the catalog main-file size and 64 KiB of scratch.
After decoding, replace that reservation with estimated retained table
storage, charging entry storage and scratch during streamed bulk validation.
Release the table charge after component publication or teardown. This bounds
accounted retention. Transient decode allocations, allocator overhead and live
objects are outside that estimate. When admission stalls, process available
work before failing required demand with `InUse`. A worker whose decoded
result cannot fit also returns `InUse`. Background application never falls
back to reading main files on the owner thread.

A synchronous caller submits at highest priority and flushes its request ID.
Demand raises the priority of required imports, including shared reads
already queued on the file pool. Negative, zero and positive priorities map
to low, normal and high I/O priority. Predictions start low. Positive priority
also selects high priority at CPU task launch. Promotions last for the
execution and do not preempt running work. The flush raises the admission limit
for required work to 2 GiB and waits for progress only when no event can run.
A completed failure stays shared until the last consumer releases it.
Catalog changes and main files larger than their reservations fail with
`StaleData`. A subsequent retry uses the latest revision.

Tracy correlates `Asset.SubmitRequest` and `Asset.FlushRequest` with
`Asset.PackageInterest`, `Asset.PackageIO` and summary processing in
`Asset.Load` via request and execution IDs. Queue delays are in microseconds.
Separate zones identify preparation waits, decode, bulk validation,
component application, export creation, binding, preload and PostLoad.

The GameThread pump resumes the [package event graph](ObjectLoading.md#package-event-graph)
between summaries, dependency traversal and private export slices. Fresh
singleton packages yield after at most 32 exports per construction or preload
slice and after dispatching a worker operation. The `Asset.WorkerExport`
zone identifies the execution, export index, operation, class and package.
Graph validation and PostLoad can yield while a worker owns an export.
The owner finishes [deferred callbacks](ObjectLoading.md#postload-and-deferred-work)
for the component in one event. The pump checks
the time budget (default 2 ms) between events, including within one root.
The editor host supplies 10 ms for interactive map changes. The package
graph reports the read pipeline high-water mark in `pipeline_peak_bytes`.
This covers charged read storage and scratch, excluding live object memory.
Graph steps alternate with eligible delegates when both are available.
Zero budget still permits one event. On budget exhaustion the Tracy zone
`Asset.OwnerEvent` reports the event kind, duration and pump overrun in ms. The completion
limit still counts completed jobs or callbacks. Import binding, a cycle,
a partial restore or an individual callback can exceed the time budget.
A targeted flush resumes the same graph to completion. Cancellation drops
the request's interests. If the last interest leaves during worker execution,
the pipeline retains the private application until an owner pump can retire
it or another request rejoins the same revision.
`CancelAsyncLoading` is the blocking shutdown/tools drain, while per-handle
cancellation is the ordinary nonblocking feature operation. Reentrant async
submission during a drain is rejected without callbacks, and nested drains are
idempotent; admission resumes after a tools-only drain completes.

Package residency, checked unloading and synchronous error handling remain
defined by [Asset Packages](AssetPackages.md).

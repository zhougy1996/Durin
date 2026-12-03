# Asset Streaming

Summary: GameThread request ownership, batch results and completion over the shared asset loader.
Modules: Engine

Last reviewed: 2026-11-17

## Managers and requests

Include `Engine/StreamableManager.h`. `GetStreamableManager()` supplies the default
owner; explicitly owned `FStreamableManager` instances scope local features such
as thumbnail sessions. All instances reuse the same live registry, package
loader, coalesced reads, SCC completion and GC graph. A manager is not another
resident-package cache. Scene request handles transferred to Worlds use the
default manager so their lifetime continues past the scene operation.

`RequestAsyncLoad(FStreamableAsyncLoadParams)` accepts `TargetsToStream`,
`OnComplete`, `OnCancel`, `Priority`, `bManageActiveHandle` and `DebugName`.
Durin's `ExpectedClass` extension validates every selected object. Single-object
convenience overloads accept exact soft/top-level paths. An async request with
one object target uses a single handle. Synchronous requests
accept a span of soft paths or one exact path. Package-only tools use
`RequestSyncLoadPackage` / `RequestAsyncLoadPackage`, selecting a package without
inventing an asset export. There are no free object request functions or
mandatory expected-result wrappers. Stalled start, download, JIT and update
options are absent until implemented.

Submission, observation, destruction and callbacks belong to GameThread.
Async requests always return a handle. Empty requests succeed with no targets;
invalid targets produce errors in their slots. Ordinary errors and resident
hits complete through the pump. Public completion delegates are queued for a
later frame.
Guard or closed-runtime admission produces a terminal failed handle without
callbacks. Sync requests finish before returning and have no callback.

`FStreamableManager::CreateErrorHandle` returns an unmanaged, unregistered,
terminal canceled handle carrying its supplied `UnifiedError::FError`.
Its optional load parameters supply the debug name and target identities; supplied
targets have null object slots and the same error in every slot. It starts no load,
invokes no completion callback and does not report HasLoadCompleted. It can be created without a
live manager instance, following the role of UE's
[CreateErrorHandle](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FStreamableManager/CreateErrorHandle).

Managed handles are strongly owned by their manager until explicit release,
cancellation or manager destruction, including completed failed requests. Other requests are
tracked weakly. `GetActiveHandles`, `IsManaged`, `GetDebugName` and `GetOwningManager` expose
the request owners without introducing another package table. `GetOwningManager`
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
a completed failed load remains active even with no loaded objects. A weak
result can remain resident through another owner after release. Object completion says nothing
about compilation or render-resource readiness.

`GetRequestedAssets` and `GetLoadedAssets` preserve input ordering and duplicates.
Every object target has a slot, including
invalid/missing targets whose object is null. Successful duplicate paths observe
the same object. `GetLoadedAsset` selects the first slot, which can be null;
`GetLoadedPackage` observes the first retained package, including package-only
requests and combinations of packages. Class validation,
subobject selection and redirects use ordinary loading. `GetError` returns one
optional error. A completed combination selects the first object-target error in
input order, falling back to the first request-level error. The selected error
retains its original context through nested combinations. Partial success keeps
its successful objects active.

`GetLoadedCount` reports completed and requested loads, including failed loads
and duplicate inputs. A package-only request counts as one load. Cancellation
preserves the count already completed and adds no error. `GetProgress` and
`GetLoadProgress` return the completed fraction while pending, or zero when there
are no requests. Once `HasLoadCompleted` is true, progress is one. Combined handles
keep their counts after detaching their children.

Each manager keeps one strong reference per object identity in its streamable
items. Active requests hold counts on those entries for their selected objects,
packages and package-request exports. A combined request acquires its own counts
from its manager, including when a child uses a different manager. `ReleaseHandle`
drops this request's counts and removes entries whose last owner released them.
Release waits for loading to finish and for any queued completion callback to
be delivered. Release never suppresses completion and
never requests global GC. Destruction, cancellation and successful package-load
publication likewise do not request collection merely because ownership changes.
After release, successful result slots use weak identities
and can become null after collection, while their historical reports remain.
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
Child start and completion refresh their parents directly. Child cancellation
queues affected parents for the pump so cancellation delegates run outside the
child's cancellation stack.

`CreateCombinedHandle` flattens children in child order and target order, retaining
child observations and its own copy of each successfully loaded object's/package's
GC ownership. It settles after every child reaches a terminal state. A canceled
child leaves a null result slot and successful peers stay retained. When every
child was canceled and there is no load error, the combined handle is canceled.
An existing load error remains observable alongside canceled children.
Null children fail the combination with InvalidPath. Empty combinations succeed.
Children may already be completed or released; released results remain weak
historical observations and are never silently reloaded.

Canceling or releasing a combined parent detaches its back-links from children.
Shared children can remain active through another parent or a direct caller. Internal
batch children are private consumers and are canceled when their owning batch
is canceled. A parent acquires existing child results on submission and captures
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
`SetStreamableDelegateDelayFrames` sets the delay for newly queued public
completion delegates. The default and minimum are one frame, so the read leases
from the completion pump can retire before delegate execution.
Requests for the same root package share active reads across managers. Higher
priority pending requests start first. Requests with equal priority keep their
queue order. The loading service keeps execution paths, expected class and priority
with each pending or in-flight request. The backend limits detached reads to two
closures of at most 256 MiB of main-package bytes each. File leases are released
before callback delivery. A changed catalog revision fails with StaleData;
callers may retry. Main-file dependencies outside the captured closure fail
rather than falling back to synchronous reads.

Codec decoding, object construction/restoration, resource registration and
validation/PostLoad still execute atomically on GameThread. The pump budget
(default 2 ms, one completion unit) is checked between units, not inside a
package component or callback. It is not a hard frame-time guarantee.
`CancelAsyncLoading` is the blocking shutdown/tools drain, while per-handle
cancellation is the ordinary nonblocking feature operation. Reentrant async
submission during a drain is rejected without callbacks, and nested drains are
idempotent; admission resumes after a tools-only drain completes.

Package residency, checked unloading and detailed synchronous reports remain
defined by [Asset Packages](AssetPackages.md).
